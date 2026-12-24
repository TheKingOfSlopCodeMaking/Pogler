#include "Runtime/WorldObjects.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <limits>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "Core/Assert.h"
#include "Core/Time.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

namespace nova {
namespace {

constexpr const char* kHeader = "NOVA-OBJECTS 1";
constexpr size_t kMostTasks = 160;     // chunks being worked on at once
constexpr size_t kMostChunks = 60'000; // of one change

f64 Now() {
    return std::chrono::duration<f64>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

WorldObjects::WorldObjects(ObjectLibrary& library, Base base, Ground ground, i32 bottomVoxel)
    : m_library(library), m_base(std::move(base)), m_ground(std::move(ground)), m_bottom(bottomVoxel) {}

WorldObjects::~WorldObjects() {
    if (m_now && m_world) {
        m_world->jobs.Wait(m_now->shaping);
        for (const auto& task : m_now->tasks) {
            m_world->jobs.Wait(task->handle);
        }
    }
}

std::function<std::unique_ptr<voxel::WorldShape>()> WorldObjects::Shaper(const ObjectSpec& spec) {
    switch (spec.kind) {
    case ObjectSpec::Kind::Model: {
        const ObjectLibrary::Model* m = m_library.Get(spec.model);
        return [model = m->model, ids = m->ids, pose = spec.Pose()] { return voxel::MakeModelShape(model, ids, pose); };
    }
    case ObjectSpec::Kind::Relief:
        return [settings = spec.relief, pose = spec.Pose()] { return voxel::MakeReliefShape(settings, pose); };
    case ObjectSpec::Kind::Road: break;
    }
    const auto part = [&](const char* name) {
        const ObjectLibrary::Model* m = m_library.Get(name);
        return voxel::RoadParts::Part{m->model, m->ids};
    };
    voxel::RoadParts parts{.deck = part(kRoadDeck), .pier = part(kRoadPier), .lamp = part(kRoadLamp)};
    voxel::RoadSettings settings{.piers = spec.piers, .lamps = spec.lamps};
    for (const ObjectSpec::Point& p : spec.points) {
        constexpr f64 kSize = static_cast<f64>(voxel::kDefaultVoxelSize);
        settings.points.push_back({static_cast<f64>(p[0]) / kSize, std::round(static_cast<f64>(p[1]) / kSize), static_cast<f64>(p[2]) / kSize});
    }
    return [parts = std::move(parts), settings = std::move(settings), ground = m_ground, bottom = m_bottom] {
        return voxel::MakeRoadShape(parts, settings, ground, bottom);
    };
}


Result<void> WorldObjects::AddStanding(ObjectId id, const ObjectSpec& spec) {
    std::vector<std::string> models;
    if (spec.kind == ObjectSpec::Kind::Model) {
        models = {spec.model};
    } else if (spec.kind == ObjectSpec::Kind::Road) {
        models = {kRoadDeck, kRoadPier, kRoadLamp};
    }
    for (const std::string& name : models) {
        if (const auto read = m_library.GetNow(name); !read) {
            return std::unexpected(read.error());
        }
    }
    m_objects.push_back({id, spec, Shaper(spec)()});
    return {};
}

WorldObjects::Stamper WorldObjects::StandingStamper() const {
    // By chunk: most chunks have none, and a world has tens of thousands of them.
    using Shapes = std::vector<std::shared_ptr<const voxel::WorldShape>>;
    auto at = std::make_shared<std::unordered_map<voxel::ChunkCoord, Shapes, voxel::ChunkCoordHash>>();
    for (const Object& o : m_objects) {
        for (const voxel::ChunkCoord& c : o.shape->Chunks()) {
            (*at)[c].push_back(o.shape);
        }
    }
    return [at](voxel::ChunkCoord coord, std::span<voxel::MaterialId> buffer) {
        bool any = false;
        if (const auto here = at->find(coord); here != at->end()) {
            for (const auto& shape : here->second) {
                any |= shape->Rasterize(coord, buffer);
            }
        }
        return any;
    };
}

void WorldObjects::Change(ObjectId id, std::optional<ObjectSpec> spec) {
    // Only the last wish for an object counts, as long as it was not begun.
    std::erase_if(m_queue, [&](const Wanted& w) { return w.id == id && !w.adopt; });
    m_queue.push_back({id, std::move(spec)});
}

void WorldObjects::Adopt(std::vector<std::pair<ObjectId, ObjectSpec>> list) {
    NOVA_VERIFY(!m_now && m_queue.empty(), "a list is taken over before anything is changed");
    std::vector<Object> before = std::exchange(m_objects, {});
    for (auto& [id, spec] : list) {
        const auto same = std::ranges::find_if(before, [&](const Object& o) { return o.id == id && o.spec == spec; });
        if (same != before.end()) {
            m_objects.push_back(*same);
        } else {
            m_queue.push_back({id, std::move(spec), true}); // its shape is made in the background
        }
    }
}

const WorldObjects::Object* WorldObjects::Find(ObjectId id) const {
    const auto found = std::ranges::find(m_objects, id, &Object::id);
    return found != m_objects.end() ? &*found : nullptr;
}

const WorldObjects::Object* WorldObjects::At(voxel::VoxelCoord v, voxel::MaterialId material) const {
    for (auto it = m_objects.rbegin(); it != m_objects.rend(); ++it) {
        if (it->shape->At(v) == material) {
            return &*it;
        }
    }
    return nullptr;
}

bool WorldObjects::IsBusyWith(ObjectId id) const {
    return (m_now && m_now->wanted.id == id) || std::ranges::any_of(m_queue, [&](const Wanted& w) { return w.id == id; });
}

void WorldObjects::StartTask(voxel::ChunkCoord coord) {
    auto task = std::make_unique<ChunkTask>();
    task->coord = coord;
    task->before = m_world->voxels.ShareChunk(coord);
    task->version = m_world->voxels.Version(coord);
    task->fresh = !task->before && task->version == 0 && !m_world->wasGenerated(coord);
    ChunkTask* raw = task.get();
    task->handle = m_world->jobs.Submit([this, raw] { RunTask(*raw); }, {}, jobs::JobPriority::High);
    m_now->tasks.push_back(std::move(task));
}

// On a worker: `m_now` stays as it is until all tasks are done.
void WorldObjects::RunTask(ChunkTask& task) const {
    const Work& work = *m_now;
    thread_local std::vector<voxel::MaterialId> now, mine, below;
    constexpr size_t kCells = static_cast<size_t>(voxel::kChunkVolume);
    now.assign(kCells, voxel::kAirMaterial);
    if (task.before) {
        task.before->DecodeMaterials(now);
    } else if (task.fresh) {
        m_base(task.coord, now);
    }
    bool fresh = false;
    if (task.fresh) {
        fresh = std::ranges::any_of(now, [](voxel::MaterialId m) { return m != voxel::kAirMaterial; });
    }
    u32 changed = 0;
    if (work.old) {
        mine.assign(kCells, voxel::kAirMaterial);
        const bool had = work.old->Rasterize(task.coord, mine);
        if (work.shape) { // where a road was not bent it stays as it is, with its holes
            below.assign(kCells, voxel::kAirMaterial);
            work.shape->Rasterize(task.coord, below);
            if (mine == below && !fresh) {
                return;
            }
        }
        if (had) {
            below.assign(kCells, voxel::kAirMaterial);
            m_base(task.coord, below);
            for (const auto& other : work.others) {
                other->Rasterize(task.coord, below);
            }
            for (size_t i = 0; i < kCells; ++i) {
                // What was knocked out or built over is not the object's any more.
                if (mine[i] != voxel::kAirMaterial && now[i] == mine[i]) {
                    changed += below[i] != now[i] ? 1u : 0u;
                    now[i] = below[i];
                }
            }
        }
    }
    if (work.shape) {
        mine.assign(kCells, voxel::kAirMaterial);
        if (work.shape->Rasterize(task.coord, mine)) {
            for (size_t i = 0; i < kCells; ++i) {
                if (mine[i] != voxel::kAirMaterial && now[i] != mine[i]) {
                    ++changed;
                    now[i] = mine[i];
                }
            }
        }
    }
    task.changed = changed;
    if (changed > 0 || fresh) {
        auto after = std::make_shared<voxel::Chunk>(voxel::Chunk::FromMaterials(now));
        task.after = after->IsEmpty() ? nullptr : std::move(after);
        task.changed = std::max(changed, 1u);
    }
}

void WorldObjects::Finish(std::string problem) {
    Work& work = *m_now;
    if (problem.empty()) {
        const auto found = std::ranges::find(m_objects, work.wanted.id, &Object::id);
        if (!work.wanted.spec) {
            if (found != m_objects.end()) {
                m_objects.erase(found);
            }
        } else if (found != m_objects.end()) {
            found->spec = std::move(*work.wanted.spec);
            found->shape = work.shape;
        } else {
            m_objects.push_back({work.wanted.id, std::move(*work.wanted.spec), work.shape});
        }
    }
    work.report.problem = std::move(problem);
    work.report.seconds = Now() - work.startedAt;
    m_finished.push_back(std::move(work.report));
    m_now.reset();
}

void WorldObjects::Update(f64 budgetSeconds) {
    if (!m_world) {
        return;
    }
    Stopwatch clock;
    if (!m_now) {
        if (m_queue.empty()) {
            return;
        }
        m_now.emplace();
        m_now->wanted = std::move(m_queue.front());
        m_queue.pop_front();
        m_now->report.id = m_now->wanted.id;
        m_now->startedAt = Now();
        if (const Object* old = Find(m_now->wanted.id)) {
            m_now->old = old->shape;
        }
        for (const Object& o : m_objects) {
            if (o.id != m_now->wanted.id) {
                m_now->others.push_back(o.shape);
            }
        }
    }
    Work& work = *m_now;
    if (!work.shapeStarted) {
        if (work.wanted.spec) {
            if (!m_library.IsReady(*work.wanted.spec)) {
                if (std::string problem = m_library.ProblemOf(*work.wanted.spec); !problem.empty()) {
                    Finish(std::move(problem));
                }
                return; // its model is being read
            }
            work.shaping = m_world->jobs.Submit([&shape = work.shape, make = Shaper(*work.wanted.spec)] { shape = make(); });
        }
        work.shapeStarted = true;
    }
    if (!work.placed) {
        if (!work.shaping.IsComplete()) {
            return;
        }
        std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> all;
        for (const voxel::WorldShape* shape : {work.old.get(), work.shape.get()}) {
            if (shape) {
                all.insert(shape->Chunks().begin(), shape->Chunks().end());
            }
        }
        if (work.shape && work.shape->Chunks().empty()) {
            Finish("there is nothing to build");
            return;
        }
        if (all.size() > kMostChunks) {
            Finish("it is too large");
            return;
        }
        if (!work.wanted.adopt && !std::ranges::all_of(all, [&](const voxel::ChunkCoord& c) { return m_world->isLoaded(c); })) {
            Finish("it reaches out of the world");
            return;
        }
        work.chunks.assign(all.begin(), all.end());
        std::ranges::sort(work.chunks, [](const voxel::ChunkCoord& a, const voxel::ChunkCoord& b) { // grows from the ground up
            return std::tie(a.y, a.z, a.x) > std::tie(b.y, b.z, b.x);
        });
        voxel::ChunkCoord lo{std::numeric_limits<i32>::max(), std::numeric_limits<i32>::max(), std::numeric_limits<i32>::max()};
        voxel::ChunkCoord hi{std::numeric_limits<i32>::min(), std::numeric_limits<i32>::min(), std::numeric_limits<i32>::min()};
        for (const voxel::ChunkCoord& c : work.chunks) {
            lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
            hi = {std::max(hi.x, c.x + 1), std::max(hi.y, c.y + 1), std::max(hi.z, c.z + 1)};
        }
        if (!work.chunks.empty()) {
            work.report.min = voxel::ChunkOrigin(lo);
            work.report.max = voxel::ChunkOrigin(hi);
        }
        if (work.wanted.adopt) {
            work.chunks.clear();
        }
        work.placed = true;
    }
    // Put in what is ready.
    std::vector<voxel::ChunkCoord> again;
    std::erase_if(work.tasks, [&](std::unique_ptr<ChunkTask>& task) {
        if (!task->handle.IsComplete() || clock.Elapsed() > budgetSeconds) {
            return false;
        }
        if (m_world->voxels.Version(task->coord) != task->version) {
            again.push_back(task->coord); // it changed meanwhile
        } else if (task->changed > 0) {
            work.report.voxels += task->changed;
            m_world->voxels.ReplaceChunk(task->coord, std::move(task->after));
        }
        return true;
    });
    work.chunks.insert(work.chunks.end(), again.begin(), again.end());
    while (!work.chunks.empty() && work.tasks.size() < kMostTasks && clock.Elapsed() < budgetSeconds) {
        const voxel::ChunkCoord coord = work.chunks.back();
        work.chunks.pop_back();
        StartTask(coord);
    }
    if (work.chunks.empty() && work.tasks.empty()) {
        Finish({});
    }
}

std::vector<WorldObjects::Finished> WorldObjects::TakeFinished() { return std::exchange(m_finished, {}); }

std::string WorldObjects::List() const {
    std::string text = std::string(kHeader) + "\n";
    for (const Object& o : m_objects) {
        text += std::format("{} {}\n", o.id, o.spec.Text());
    }
    return text;
}

Result<std::vector<std::pair<ObjectId, ObjectSpec>>> WorldObjects::ReadList(std::string_view text) {
    std::vector<std::pair<ObjectId, ObjectSpec>> list;
    bool header = false;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (!header) {
            if (line != kHeader) {
                return MakeError("this is not a list of objects");
            }
            header = true;
            continue;
        }
        if (line.empty()) {
            continue;
        }
        ObjectId id = 0;
        const auto [rest, error] = std::from_chars(line.data(), line.data() + line.size(), id);
        if (error != std::errc{} || id == 0) {
            return MakeError("cannot read '{}'", line.substr(0, 80));
        }
        auto spec = ObjectSpec::Parse(line.substr(static_cast<size_t>(rest - line.data())));
        if (!spec) {
            return std::unexpected(spec.error());
        }
        list.emplace_back(id, std::move(*spec));
    }
    return header ? Result<std::vector<std::pair<ObjectId, ObjectSpec>>>(std::move(list)) : MakeError("the list of objects is empty");
}

} // namespace nova
