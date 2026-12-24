#include "Runtime/ObjectSpec.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

#include "Voxel/VoxelConstants.h"

namespace nova {
namespace {

std::vector<std::string_view> Words(std::string_view line) {
    std::vector<std::string_view> words;
    while (true) {
        const size_t begin = line.find_first_not_of(" \t\r\n");
        if (begin == std::string_view::npos) {
            return words;
        }
        line.remove_prefix(begin);
        const size_t end = std::min(line.find_first_of(" \t\r\n"), line.size());
        words.push_back(line.substr(0, end));
        line.remove_prefix(end);
    }
}

bool Number(std::string_view word, f32& out) {
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), out);
    return error == std::errc{} && end == word.data() + word.size() && std::isfinite(out);
}

bool IsPlace(const ObjectSpec::Point& p) {
    return std::ranges::all_of(p, [](f32 v) { return std::abs(v) <= ObjectSpec::kFarthest; });
}

} // namespace

bool IsModelName(std::string_view name) {
    if (name.empty() || name.size() > 64 || name.front() == '/' || name.back() == '/' || name.find("//") != std::string_view::npos) {
        return false;
    }
    return std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '/';
    });
}

Result<ObjectSpec> ObjectSpec::Parse(std::string_view line) {
    const std::vector<std::string_view> words = Words(line);
    const auto bad = [&] { return MakeError("cannot read the object '{}'", line.substr(0, 80)); };
    if (words.empty()) {
        return bad();
    }
    ObjectSpec spec;
    std::vector<f32> n;
    const auto numbers = [&](size_t from) {
        for (size_t i = from; i < words.size(); ++i) {
            if (!Number(words[i], n.emplace_back())) {
                return false;
            }
        }
        return true;
    };
    const auto pose = [&] {
        spec.position = {n[0], n[1], n[2]};
        for (size_t i = 0; i < 3; ++i) {
            spec.degrees[i] = std::remainder(n[3 + i], 360.0f);
        }
        return IsPlace(spec.position);
    };
    if (words[0] == "model") {
        if (words.size() != 8 || !IsModelName(words[1]) || !numbers(2) || !pose()) {
            return bad();
        }
        spec.model = words[1];
        return spec;
    }
    if (words[0] == "relief") {
        spec.kind = Kind::Relief;
        if (words.size() != 13 || !numbers(1) || !pose() || n[11] < 0.0f || n[11] > 1.0e6f) {
            return bad();
        }
        spec.relief = voxel::Clamped({.width = n[6], .depth = n[7], .base = n[8], .hills = n[9], .scale = n[10], .seed = static_cast<u32>(n[11])});
        return spec;
    }
    if (words[0] == "road") {
        spec.kind = Kind::Road;
        if (words.size() < 9 || (words.size() - 3) % 3 != 0 || (words.size() - 3) / 3 > kMaxRoadPoints || !numbers(1)) {
            return bad();
        }
        spec.piers = n[0] != 0.0f;
        spec.lamps = n[1] != 0.0f;
        for (size_t i = 2; i < n.size(); i += 3) {
            spec.points.push_back({n[i], n[i + 1], n[i + 2]});
            if (!IsPlace(spec.points.back())) {
                return bad();
            }
        }
        return spec;
    }
    return bad();
}

std::string ObjectSpec::Text() const {
    const std::string pose = std::format("{:.3f} {:.3f} {:.3f} {:.2f} {:.2f} {:.2f}", position[0], position[1], position[2], degrees[0], degrees[1], degrees[2]);
    switch (kind) {
    case Kind::Model: return std::format("model {} {}", model, pose);
    case Kind::Relief:
        return std::format("relief {} {:.3f} {:.3f} {:.3f} {:.3f} {:.3f} {}", pose, relief.width, relief.depth, relief.base, relief.hills,
                           relief.scale, relief.seed);
    case Kind::Road: break;
    }
    std::string text = std::format("road {} {}", piers ? 1 : 0, lamps ? 1 : 0);
    for (const Point& p : points) {
        text += std::format(" {:.3f} {:.3f} {:.3f}", p[0], p[1], p[2]);
    }
    return text;
}

voxel::ShapePose ObjectSpec::Pose() const {
    voxel::ShapePose pose{.degrees = degrees};
    for (size_t i = 0; i < 3; ++i) { // whole voxels, so that things that are not turned askew stay as they were modelled
        pose.position[i] = std::round(static_cast<f64>(position[i]) / static_cast<f64>(voxel::kDefaultVoxelSize));
    }
    return pose;
}

std::string ObjectSpec::Title() const {
    switch (kind) {
    case Kind::Model: return model;
    case Kind::Relief: return std::format("Hilly platform, {:.0f} x {:.0f} m", relief.width, relief.depth);
    case Kind::Road: break;
    }
    return std::format("Motorway through {} points", points.size());
}

} // namespace nova
