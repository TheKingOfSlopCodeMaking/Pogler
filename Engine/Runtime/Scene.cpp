#include "Runtime/Scene.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>

#include "Runtime/PlacedModels.h"
#include "Voxel/VoxelConstants.h"

namespace nova {
namespace {

i32 Voxels(f32 meters) { return static_cast<i32>(std::lround(meters / voxel::kDefaultVoxelSize)); }
i32 ChunkBelow(i32 v) { return voxel::ChunkOf({v, 0, 0}).x; }
i32 ChunkAbove(i32 v) { return voxel::ChunkOf({v - 1, 0, 0}).x + 1; }

std::vector<std::string_view> Words(std::string_view line) {
    std::vector<std::string_view> words;
    while (true) {
        const size_t begin = line.find_first_not_of(" \t\r");
        if (begin == std::string_view::npos || line[begin] == '#') {
            return words;
        }
        line.remove_prefix(begin);
        const size_t end = std::min(line.find_first_of(" \t\r"), line.size());
        words.push_back(line.substr(0, end));
        line.remove_prefix(end);
    }
}

bool Number(std::string_view word, f32& out) {
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), out);
    return error == std::errc{} && end == word.data() + word.size() && std::isfinite(out);
}

std::optional<voxel::MaterialId> MaterialNamed(std::string_view name) {
    constexpr std::pair<std::string_view, voxel::MaterialId> kNames[] = {
        {"stone", voxel::materials::Stone}, {"dirt", voxel::materials::Dirt},         {"grass", voxel::materials::Grass},
        {"sand", voxel::materials::Sand},   {"concrete", voxel::materials::Concrete},
    };
    for (const auto& [known, id] : kNames) {
        if (known == name) {
            return id;
        }
    }
    return std::nullopt;
}

} // namespace

Result<Scene> Scene::Parse(std::string_view text, const std::filesystem::path& folder) {
    Scene scene;
    u32 lineNumber = 0;
    bool header = false;
    std::optional<voxel::HillsSettings> hillsSettings;
    std::vector<voxel::HillsClearing> clearings;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        const std::vector<std::string_view> words = Words(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
        ++lineNumber;
        if (words.empty()) {
            continue;
        }
        const std::string_view what = words[0];
        if (!header) {
            if (words.size() != 2 || what != "NOVA-SCENE" || words[1] != "1") {
                return MakeError("line {}: a scene starts with 'NOVA-SCENE 1'", lineNumber);
            }
            header = true;
            continue;
        }
        // `skip` words (a file name), then exactly `count` numbers.
        std::array<f32, 8> n{};
        const auto numbers = [&](size_t skip, size_t count) {
            if (words.size() < 1 + skip + count) {
                return false;
            }
            for (size_t i = 0; i < count; ++i) {
                if (!Number(words[1 + skip + i], n[i])) {
                    return false;
                }
            }
            return true;
        };
        const auto exactly = [&](size_t skip, size_t count) { return words.size() == 1 + skip + count && numbers(skip, count); };
        const auto file = [&] { return folder / std::filesystem::path(std::u8string(words[1].begin(), words[1].end())); };
        bool good = false;
        if (what == "time" && (good = exactly(0, 1))) {
            scene.hour = n[0];
        } else if (what == "clouds" && (good = exactly(0, 1))) {
            scene.clouds = std::clamp(n[0], 0.0f, 1.0f);
        } else if (what == "fog" && (good = exactly(0, 1))) {
            scene.fog = std::max(n[0], 0.0f);
        } else if (what == "bottom" && (good = exactly(0, 1))) {
            scene.bottom = n[0];
        } else if (what == "river" && (good = exactly(0, 6) && n[0] < n[2] && n[1] < n[3] && n[5] < n[4])) {
            scene.river = River{n[0], n[1], n[2], n[3], n[4], n[5]};
        } else if (what == "ground" && words.size() == 7 && numbers(0, 5) && n[0] < n[2] && n[1] < n[3]) {
            const auto material = MaterialNamed(words[6]);
            if ((good = material.has_value())) {
                scene.grounds.push_back({n[0], n[1], n[2], n[3], n[4], *material});
            }
        } else if (what == "hills" && (good = exactly(0, 8) && n[0] < n[2] && n[1] < n[3] && n[7] >= 0.0f && n[7] < 1e9f)) {
            hillsSettings = voxel::HillsSettings{n[0], n[1], n[2], n[3], n[4], n[5], n[6], static_cast<u32>(n[7])};
        } else if (what == "clearing" && (good = exactly(0, 3) && n[2] > 0.0f)) {
            clearings.push_back({n[0], n[1], n[2]});
        } else if (what == "model" && (good = exactly(1, 3))) {
            scene.models.push_back({file(), n[0], n[1], n[2]});
        } else if (what == "object" && words.size() > 2) {
            std::string line;
            for (size_t i = 1; i < words.size(); ++i) {
                line.append(words[i]).append(" ");
            }
            if (auto object = ObjectSpec::Parse(line)) {
                good = true;
                scene.objects.push_back(std::move(*object));
            }
        } else if (what == "area" && (good = exactly(0, 5) && n[0] < n[2] && n[1] < n[3])) {
            scene.area = Area{n[0], n[1], n[2], n[3], n[4]};
        } else if (what == "boat" && (good = exactly(1, 3))) {
            scene.boat = Actor{file(), n[0], n[1], n[2]};
        } else if (what == "hero" && (good = exactly(1, 3))) {
            scene.hero = Actor{file(), n[0], n[1], n[2]};
        } else if (what == "launcher" && (good = exactly(1, 3))) {
            scene.launcher = Actor{file(), n[0], n[1], n[2]};
        } else if (what == "car" && (good = exactly(1, 3))) {
            scene.car = Actor{file(), n[0], n[1], n[2]};
        } else if (what == "camera" && (good = exactly(0, 5))) {
            scene.camera = {n[0], n[1], n[2], n[3], n[4]};
        }
        if (!good) {
            return MakeError("line {}: cannot read '{}'", lineNumber, what);
        }
    }
    if (!header) {
        return MakeError("the scene is empty");
    }
    if (!clearings.empty() && !hillsSettings) {
        return MakeError("a clearing needs hills around it");
    }
    if (hillsSettings) {
        scene.hills = std::make_shared<const voxel::Hills>(*hillsSettings, clearings);
    }
    if (scene.boat && !scene.hero) {
        return MakeError("a boat needs a hero to drive it");
    }
    if (scene.car && !scene.hero) {
        return MakeError("a car needs a hero to drive it");
    }
    if (scene.launcher && !scene.hero) {
        return MakeError("a launcher needs a hero to carry it");
    }
    if (scene.boat && !scene.river) {
        return MakeError("a boat needs a river");
    }
    return scene;
}

Result<Scene> Scene::Load(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return MakeError("cannot open the scene {}", file.string());
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::error_code ec;
    auto scene = Parse(text, std::filesystem::absolute(file, ec).parent_path());
    return scene ? std::move(scene) : MakeError("{}: {}", file.string(), scene.error().message);
}

water::RiverBox Scene::RiverVoxels() const {
    if (!river) {
        return {};
    }
    return {Voxels(river->minX), Voxels(river->minZ), Voxels(river->maxX), Voxels(river->maxZ),
            river->level / voxel::kDefaultVoxelSize};
}

u32 Scene::FillGround(voxel::ChunkCoord coord, std::vector<voxel::MaterialId>& buffer) const {
    const voxel::VoxelCoord o = voxel::ChunkOrigin(coord);
    u32 solid = 0;
    const auto fill = [&](i32 x0, i32 z0, i32 x1, i32 z1, i32 top, voxel::MaterialId material) {
        for (i32 y = o.y; y < std::min(top, o.y + voxel::kChunkEdge); ++y) {
            for (i32 z = std::max(z0, o.z); z < std::min(z1, o.z + voxel::kChunkEdge); ++z) {
                for (i32 x = std::max(x0, o.x); x < std::min(x1, o.x + voxel::kChunkEdge); ++x) {
                    voxel::MaterialId& v = buffer[voxel::Chunk::Index(x - o.x, y - o.y, z - o.z)];
                    solid += v == voxel::kAirMaterial ? 1u : 0u;
                    v = material;
                }
            }
        }
    };
    if (river) {
        fill(Voxels(river->minX), Voxels(river->minZ), Voxels(river->maxX), Voxels(river->maxZ), Voxels(river->bed),
             voxel::materials::Sand);
    }
    for (const Ground& g : grounds) {
        fill(Voxels(g.minX), Voxels(g.minZ), Voxels(g.maxX), Voxels(g.maxZ), Voxels(g.top), g.material);
    }
    if (hills) {
        solid += hills->Fill(coord, buffer);
    }
    return solid;
}

i32 Scene::BottomVoxel() const { return Voxels(bottom); }

i32 Scene::GroundAt(f64 x, f64 z) const {
    const auto within = [&](const auto& box) {
        return x >= Voxels(box.minX) && x < Voxels(box.maxX) && z >= Voxels(box.minZ) && z < Voxels(box.maxZ);
    };
    i32 height = river && within(*river) ? Voxels(river->bed) : BottomVoxel();
    for (const Ground& g : grounds) {
        if (within(g)) {
            height = std::max(height, Voxels(g.top));
        }
    }
    const i32 vx = static_cast<i32>(std::floor(x)), vz = static_cast<i32>(std::floor(z));
    return hills && hills->Contains(vx, vz) ? std::max(height, hills->Top(vx, vz)) : height;
}

StreamingSettings Scene::Streaming(const PlacedModels& placed, std::span<const voxel::ChunkCoord> others) const {
    // Loaded: the ground and the models. The river may reach much further than its loaded bed.
    struct Box {
        i32 x0, y0, z0, x1, y1, z1; // chunks, max exclusive
    };
    std::vector<Box> boxes;
    const i32 low = ChunkBelow(Voxels(bottom));
    Box all{std::numeric_limits<i32>::max(), low, std::numeric_limits<i32>::max(), std::numeric_limits<i32>::min(), low + 1,
            std::numeric_limits<i32>::min()};
    const auto add = [&](i32 x0, i32 y0, i32 z0, i32 x1, i32 y1, i32 z1) {
        const Box b{ChunkBelow(x0), std::max(ChunkBelow(y0), low), ChunkBelow(z0), ChunkAbove(x1), ChunkAbove(y1), ChunkAbove(z1)};
        boxes.push_back(b);
        all = {std::min(all.x0, b.x0), low, std::min(all.z0, b.z0), std::max(all.x1, b.x1), std::max(all.y1, b.y1), std::max(all.z1, b.z1)};
    };
    for (const Ground& g : grounds) {
        add(Voxels(g.minX), Voxels(bottom), Voxels(g.minZ), Voxels(g.maxX), Voxels(g.top), Voxels(g.maxZ));
    }
    for (size_t i = 0; i < placed.Count(); ++i) {
        const voxel::VoxelCoord a = placed.Origin(i);
        const std::array<u32, 3> s = placed.Size(i);
        add(a.x, a.y, a.z, a.x + static_cast<i32>(s[0]), a.y + static_cast<i32>(s[1]), a.z + static_cast<i32>(s[2]));
    }
    if (hills) { // column by column: most of the box above the land is air
        const auto [x0, z0, x1, z1] = hills->Bounds();
        for (i32 z = ChunkBelow(z0); z < ChunkAbove(z1); ++z) {
            for (i32 x = ChunkBelow(x0); x < ChunkAbove(x1); ++x) {
                const i32 e = voxel::kChunkEdge;
                add(x * e, Voxels(bottom), z * e, (x + 1) * e, std::max(hills->HighestIn(x, z), Voxels(bottom) + 1), (z + 1) * e);
            }
        }
    }
    const auto include = [&](const Box& b) {
        all = {std::min(all.x0, b.x0), low, std::min(all.z0, b.z0), std::max(all.x1, b.x1), std::max(all.y1, b.y1), std::max(all.z1, b.z1)};
    };
    for (const voxel::ChunkCoord& c : others) {
        include({c.x, c.y, c.z, c.x + 1, c.y + 1, c.z + 1});
    }
    if (boxes.empty() && others.empty()) {
        all.x0 = all.z0 = 0;
        all.x1 = all.z1 = 1;
    }
    if (area) {
        include({ChunkBelow(Voxels(area->minX)), low, ChunkBelow(Voxels(area->minZ)), ChunkAbove(Voxels(area->maxX)), ChunkAbove(Voxels(area->top)),
                 ChunkAbove(Voxels(area->maxZ))});
    }
    // Some room around it: what is thrown about is still in a known place there.
    constexpr i32 kMargin = 12;
    auto loaded = std::make_shared<ChunkArea>(voxel::ChunkCoord{all.x0 - kMargin, low, all.z0 - kMargin},
                                            voxel::ChunkCoord{all.x1 + kMargin, all.y1 + 2, all.z1 + kMargin});
    for (const Box& b : boxes) {
        loaded->MarkContent({b.x0, b.y0, b.z0}, {b.x1, b.y1, b.z1});
    }
    for (const voxel::ChunkCoord& c : others) {
        loaded->MarkContent(c, {c.x + 1, c.y + 1, c.z + 1});
    }
    return {.minChunkY = low, .maxChunkY = all.y1 + 2, .area = std::move(loaded)};
}

} // namespace nova

