#include "Voxel/ModelEdit.h"

#include <algorithm>
#include <cmath>

namespace nova::voxel {

void ModelBox::Include(const ModelBox& other) {
    if (other.IsEmpty()) {
        return;
    }
    if (IsEmpty()) {
        *this = other;
        return;
    }
    for (size_t i = 0; i < 3; ++i) {
        min[i] = std::min(min[i], other.min[i]);
        max[i] = std::max(max[i], other.max[i]);
    }
}

void ModelEditor::BeginStroke() {
    EndStroke();
}

void ModelEditor::EndStroke() {
    if (m_stroke.empty()) {
        return;
    }
    for (const Stroke& s : m_redo) {
        m_undoChanges -= s.size();
    }
    m_redo.clear();
    m_undoChanges += m_stroke.size();
    m_undo.push_back(std::move(m_stroke));
    m_stroke.clear();
    size_t drop = 0;
    while (m_undoChanges > kMaxUndoChanges && drop + 1 < m_undo.size()) {
        m_undoChanges -= m_undo[drop++].size();
    }
    m_undo.erase(m_undo.begin(), m_undo.begin() + static_cast<std::ptrdiff_t>(drop));
}

void ModelEditor::Touch(i32 x, i32 y, i32 z) {
    m_changed.Include({{x, y, z}, {x + 1, y + 1, z + 1}});
}

void ModelEditor::PutOne(i32 x, i32 y, i32 z, u8 value) {
    const auto& s = m_model->size;
    if (x < 0 || y < 0 || z < 0 || x >= static_cast<i32>(s[0]) || y >= static_cast<i32>(s[1]) || z >= static_cast<i32>(s[2])) {
        return;
    }
    const size_t index = m_model->Index(static_cast<u32>(x), static_cast<u32>(y), static_cast<u32>(z));
    u8& voxel = m_model->voxels[index];
    if (voxel == value || (mode == Mode::Paint && voxel == 0)) {
        return;
    }
    m_stroke.push_back({static_cast<u32>(index), voxel, value});
    voxel = value;
    Touch(x, y, z);
    m_modified = true;
}

void ModelEditor::Put(i32 x, i32 y, i32 z, u8 value) {
    const i32 mx = static_cast<i32>(m_model->size[0]) - 1 - x;
    const i32 mz = static_cast<i32>(m_model->size[2]) - 1 - z;
    PutOne(x, y, z, value);
    if (mirrorX) {
        PutOne(mx, y, z, value);
    }
    if (mirrorZ) {
        PutOne(x, y, mz, value);
        if (mirrorX) {
            PutOne(mx, y, mz, value);
        }
    }
}

void ModelEditor::Voxel(std::array<i32, 3> at, u8 value) {
    Put(at[0], at[1], at[2], value);
}

void ModelEditor::Box(std::array<i32, 3> a, std::array<i32, 3> b, u8 value) {
    std::array<i32, 3> lo{}, hi{};
    for (size_t i = 0; i < 3; ++i) {
        const i32 last = static_cast<i32>(m_model->size[i]) - 1;
        lo[i] = std::max(std::min(a[i], b[i]), 0);
        hi[i] = std::min(std::max(a[i], b[i]), last);
    }
    for (i32 y = lo[1]; y <= hi[1]; ++y) {
        for (i32 z = lo[2]; z <= hi[2]; ++z) {
            for (i32 x = lo[0]; x <= hi[0]; ++x) {
                Put(x, y, z, value);
            }
        }
    }
}

void ModelEditor::Sphere(std::array<i32, 3> c, f32 radius, u8 value) {
    Line(c, c, radius, value);
}

void ModelEditor::Line(std::array<i32, 3> a, std::array<i32, 3> b, f32 radius, u8 value) {
    const i32 r = static_cast<i32>(std::ceil(radius));
    std::array<i32, 3> lo{}, hi{};
    std::array<f32, 3> d{};
    f32 dd = 0.0f;
    for (size_t i = 0; i < 3; ++i) {
        lo[i] = std::max(std::min(a[i], b[i]) - r, 0);
        hi[i] = std::min(std::max(a[i], b[i]) + r, static_cast<i32>(m_model->size[i]) - 1);
        d[i] = static_cast<f32>(b[i] - a[i]);
        dd += d[i] * d[i];
    }
    // Thin lines keep at least the voxels the axis passes through.
    const f32 reach = std::max(radius, 0.72f);
    for (i32 y = lo[1]; y <= hi[1]; ++y) {
        for (i32 z = lo[2]; z <= hi[2]; ++z) {
            for (i32 x = lo[0]; x <= hi[0]; ++x) {
                const std::array<f32, 3> v{static_cast<f32>(x - a[0]), static_cast<f32>(y - a[1]), static_cast<f32>(z - a[2])};
                const f32 t = dd > 0.0f ? std::clamp((v[0] * d[0] + v[1] * d[1] + v[2] * d[2]) / dd, 0.0f, 1.0f) : 0.0f;
                f32 distance = 0.0f;
                for (size_t i = 0; i < 3; ++i) {
                    distance += (v[i] - d[i] * t) * (v[i] - d[i] * t);
                }
                if (distance <= reach * reach) {
                    Put(x, y, z, value);
                }
            }
        }
    }
}

void ModelEditor::Fill(std::array<i32, 3> at, u8 value, size_t maxVoxels) {
    const std::array<i32, 3> size{static_cast<i32>(m_model->size[0]), static_cast<i32>(m_model->size[1]),
                                  static_cast<i32>(m_model->size[2])};
    const auto inside = [&](const std::array<i32, 3>& p) {
        return p[0] >= 0 && p[1] >= 0 && p[2] >= 0 && p[0] < size[0] && p[1] < size[1] && p[2] < size[2];
    };
    const auto read = [&](const std::array<i32, 3>& p) {
        return m_model->voxels[m_model->Index(static_cast<u32>(p[0]), static_cast<u32>(p[1]), static_cast<u32>(p[2]))];
    };
    if (!inside(at)) {
        return;
    }
    const u8 from = read(at);
    if (from == 0 || from == value) {
        return;
    }
    std::vector<std::array<i32, 3>> open{at};
    size_t done = 0;
    while (!open.empty() && done < maxVoxels) {
        const auto p = open.back();
        open.pop_back();
        if (!inside(p) || read(p) != from) {
            continue;
        }
        Put(p[0], p[1], p[2], value);
        ++done;
        for (size_t i = 0; i < 3; ++i) {
            for (const i32 step : {-1, 1}) {
                auto q = p;
                q[i] += step;
                open.push_back(q);
            }
        }
    }
}

void ModelEditor::Apply(const Stroke& stroke, bool forward) {
    const auto put = [&](const Change& c) {
        m_model->voxels[c.index] = forward ? c.after : c.before;
        const u32 sx = m_model->size[0], sz = m_model->size[2];
        Touch(static_cast<i32>(c.index % sx), static_cast<i32>(c.index / sx / sz), static_cast<i32>(c.index / sx % sz));
    };
    // A voxel may change several times in a stroke: undo runs backwards.
    if (forward) {
        std::for_each(stroke.begin(), stroke.end(), put);
    } else {
        std::for_each(stroke.rbegin(), stroke.rend(), put);
    }
    m_modified = true;
}

void ModelEditor::Undo() {
    EndStroke();
    if (m_undo.empty()) {
        return;
    }
    Apply(m_undo.back(), false);
    m_redo.push_back(std::move(m_undo.back()));
    m_undo.pop_back();
}

void ModelEditor::Redo() {
    EndStroke();
    if (m_redo.empty()) {
        return;
    }
    Apply(m_redo.back(), true);
    m_undo.push_back(std::move(m_redo.back()));
    m_redo.pop_back();
}

void ModelEditor::ClearHistory() {
    m_undo.clear();
    m_redo.clear();
    m_stroke.clear();
    m_undoChanges = 0;
    m_changed = {};
    m_modified = false;
}

ModelBox ModelEditor::TakeChanged() {
    const ModelBox changed = m_changed;
    m_changed = {};
    return changed;
}

} // namespace nova::voxel
