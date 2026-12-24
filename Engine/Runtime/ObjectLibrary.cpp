#include "Runtime/ObjectLibrary.h"

#include <algorithm>
#include <fstream>

#include "Core/Log.h"
#include "Interop/ModelFile.h"

namespace nova {
namespace {

// Scripts that only have parts for others do not say how large a model is.
bool IsWholeModel(const std::filesystem::path& file) {
    if (file.extension() == ".nvm") {
        return true;
    }
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        if (line.starts_with("model(")) {
            return true;
        }
    }
    return false;
}

} // namespace

ObjectLibrary::ObjectLibrary(std::filesystem::path folder, voxel::MaterialRegistry& materials)
    : m_folder(std::move(folder)), m_materials(materials) {
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path& file = it->path();
        if (!it->is_regular_file(ec) || (file.extension() != ".rhai" && file.extension() != ".nvm") || !IsWholeModel(file)) {
            continue;
        }
        const std::u8string text = file.lexically_relative(m_folder).replace_extension().generic_u8string();
        if (const std::string name(text.begin(), text.end()); IsModelName(name)) {
            m_names.push_back(name);
        }
    }
    std::ranges::sort(m_names);
    m_names.erase(std::unique(m_names.begin(), m_names.end()), m_names.end());
}

ObjectLibrary::~ObjectLibrary() = default; // futures of std::async wait

bool ObjectLibrary::Has(std::string_view name) const {
    return std::ranges::binary_search(m_names, name);
}

std::filesystem::path ObjectLibrary::FileOf(const std::string& name) const {
    std::filesystem::path file = m_folder / (name + ".rhai");
    std::error_code ec;
    return std::filesystem::exists(file, ec) ? file : m_folder / (name + ".nvm");
}

Result<void> ObjectLibrary::Take(Slot& slot, Result<voxel::VoxelModel>&& read) {
    if (!read) {
        slot.problem = read.error().message;
        return std::unexpected(read.error());
    }
    auto ids = voxel::RegisterModelPalette(m_materials, *read);
    if (!ids) {
        slot.problem = ids.error().message;
        return std::unexpected(ids.error());
    }
    slot.model = {std::make_shared<const voxel::VoxelModel>(std::move(*read)), std::move(*ids)};
    return {};
}

const ObjectLibrary::Model* ObjectLibrary::Get(const std::string& name) {
    const auto [it, isNew] = m_slots.try_emplace(name);
    Slot& slot = it->second;
    if (isNew) {
        if (!Has(name)) {
            slot.problem = "there is no model '" + name + "'";
        } else {
            slot.reading = std::async(std::launch::async, [file = FileOf(name)] { return interop::LoadModel(file); });
        }
    }
    return slot.model.model ? &slot.model : nullptr;
}

std::string ObjectLibrary::Problem(const std::string& name) const {
    const auto it = m_slots.find(name);
    return it != m_slots.end() ? it->second.problem : std::string{};
}

Result<const ObjectLibrary::Model*> ObjectLibrary::GetNow(const std::string& name) {
    if (!Has(name)) {
        return MakeError("there is no model '{}' in {}", name, m_folder.string());
    }
    Slot& slot = m_slots[name];
    if (!slot.model.model) {
        const auto taken = Take(slot, slot.reading.valid() ? slot.reading.get() : interop::LoadModel(FileOf(name)));
        if (!taken) {
            return std::unexpected(taken.error());
        }
    }
    return &slot.model;
}

bool ObjectLibrary::Update() {
    const size_t before = m_materials.Count();
    for (auto& [name, slot] : m_slots) {
        if (slot.reading.valid() && slot.reading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (const auto taken = Take(slot, slot.reading.get()); !taken) {
                NOVA_LOG_WARN("Model {}: {}", name, taken.error().message);
            }
        }
    }
    return m_materials.Count() != before;
}

bool ObjectLibrary::IsReady(const ObjectSpec& spec) {
    switch (spec.kind) {
    case ObjectSpec::Kind::Model: return Get(spec.model) != nullptr;
    case ObjectSpec::Kind::Relief: return true;
    case ObjectSpec::Kind::Road: break;
    }
    bool all = true;
    for (const char* name : {kRoadDeck, kRoadPier, kRoadLamp}) {
        all = Get(name) != nullptr && all;
    }
    return all;
}

std::string ObjectLibrary::ProblemOf(const ObjectSpec& spec) const {
    if (spec.kind == ObjectSpec::Kind::Model) {
        return Problem(spec.model);
    }
    if (spec.kind == ObjectSpec::Kind::Road) {
        for (const char* name : {kRoadDeck, kRoadPier, kRoadLamp}) {
            if (std::string problem = Problem(name); !problem.empty()) {
                return problem;
            }
        }
    }
    return {};
}

} // namespace nova
