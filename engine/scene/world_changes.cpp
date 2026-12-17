#include "engine/scene/world_changes.h"

#include "engine/core/diagnostics/diagnostics.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <stdexcept>

namespace tajs::scene {
namespace {
using Section = EvaluatedStaticMeshSection;

bool same_shadow_surface(Section const& left, Section const& right) {
    auto const& a = left.material;
    auto const& b = right.material;
    // Null interfaces are skipped by the coverage test. A workflow change
    // can expose a shadow caster even if its mesh and alpha are unchanged.
    return left.null_interface() == right.null_interface() && left.authored_outward_normals == right.authored_outward_normals &&
           (left.authored_outward_normals || a.double_sided == b.double_sided) && a.alpha_cutoff == b.alpha_cutoff &&
           a.alpha_blend == b.alpha_blend &&
           ((!a.alpha_blend && a.alpha_cutoff == 0.F) || (a.opacity == b.opacity && a.base_color_texture == b.base_color_texture));
}

bool valid(Bounds const& b) {
    auto const axis = [](float lo, float hi) { return std::isfinite(lo) && std::isfinite(hi) && lo <= hi; };
    return axis(b.min.x, b.max.x) && axis(b.min.y, b.max.y) && axis(b.min.z, b.max.z);
}

void append(WorldChanges& changes, Section const& section, bool previous, bool caster) {
    if (changes.unknown_bounds)
        return;
    if (changes.count == changes.capacity || !valid(section.bounds)) {
        changes.unknown_bounds = true;
        changes.count = 0;
        return;
    }
    changes.footprints[changes.count++] = {section.id, section.primitive, section.bounds, previous, caster && section.casts_shadows};
}
} // namespace

WorldChanges compare_world_sections(std::span<Section const> previous, std::span<Section const> current,
                                    std::optional<std::span<unsigned const>> candidates) {
    static_assert(sizeof(DirectX::XMFLOAT4X4) == 16U * sizeof(float));
    static_assert(sizeof(Bounds) == 6U * sizeof(float));
    auto const equal = [](auto const& a, auto const& b) {
        return std::ranges::equal(std::as_bytes(std::span(&a, 1U)), std::as_bytes(std::span(&b, 1U)));
    };
    WorldChanges changes;
    // Do not match by row alone. Reordered or reused rows invalidate both
    // occupants, including duplicates emitted by foliage and particles.
    if (previous.size() != current.size())
        candidates.reset();
    auto const count = candidates ? candidates->size() : std::max(previous.size(), current.size());
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t const row = candidates ? (*candidates)[i] : i;
        if (row >= std::max(previous.size(), current.size()))
            throw std::out_of_range("Invalid world change candidate row.");
        auto const* a = row < previous.size() ? &previous[row] : nullptr;
        auto const* b = row < current.size() ? &current[row] : nullptr;
        bool const  replaced = !a || !b || a->surface_key() != b->surface_key();
        bool const  mesh = a && b && a->mesh != b->mesh;
        bool const  geometry = replaced || mesh || !equal(a->transform, b->transform) || !equal(a->bounds, b->bounds);
        bool const  casts = (a && a->casts_shadows) || (b && b->casts_shadows);
        bool const  caster = casts && (geometry || a->casts_shadows != b->casts_shadows || !same_shadow_surface(*a, *b));
        if (!geometry && !caster)
            continue;
        changes.membership |= replaced;
        changes.mesh_or_pose |= mesh;
        changes.geometry |= geometry;
        changes.casters |= caster;
        if (a)
            append(changes, *a, true, caster);
        if (b)
            append(changes, *b, false, caster);
    }
    // Camera-only pages can expand or collapse between unchanged source
    // casters. Preserve order and multiplicity, including duplicate keys.
    // The full geometry journal must still invalidate receiver consumers.
    if (changes.casters && changes.membership && !previous.empty() && !current.empty()) {
        auto const caster = std::views::filter(&Section::casts_shadows);
        if (std::ranges::equal(previous | caster, current | caster, [&](Section const& a, Section const& b) {
                return a.surface_key() == b.surface_key() && a.mesh == b.mesh && equal(a.transform, b.transform) &&
                       equal(a.bounds, b.bounds) && same_shadow_surface(a, b);
            })) {
            changes.casters = false;
            for (auto& footprint : std::span(changes.footprints).first(changes.count))
                footprint.caster = false;
        }
    }
    return changes;
}

bool WorldChanges::empty() const { return !(geometry || materials || lights || environment || casters); }

void WorldChanges::include_shadow_reach(bool directional, float range) {
    if (!casters)
        return;
    if (directional || !std::isfinite(range) || range <= 0.F)
        unbounded_shadows = true;
    else
        shadow_range = std::max(shadow_range, range);
}

WorldChangeHistory::WorldChangeHistory(std::uint64_t world) : current_{world ? world : diagnostics::next_id(), diagnostics::next_id(), 0} {}

void WorldChangeHistory::publish(WorldChanges const& changes) {
    if (current_.revision && changes.empty())
        return;
    (*ring_)[current_.revision % depth] = changes;
    ++current_.revision;
}

std::optional<WorldChanges> WorldChangeHistory::lookup(WorldRevision revision) const {
    if (revision.world != current_.world || revision.generation != current_.generation || !revision.revision ||
        revision.revision > current_.revision || current_.revision - revision.revision >= depth)
        return std::nullopt;
    return (*ring_)[(revision.revision - 1) % depth];
}

WorldInvalidation WorldChangeHistory::since(WorldRevision cursor, ChangeConsumer consumer) const {
    auto const full = [&] { return WorldInvalidation{.through = current_, .full = true}; };
    if (cursor.world != current_.world || cursor.generation != current_.generation || cursor.revision > current_.revision ||
        current_.revision - cursor.revision > depth)
        return full();
    WorldInvalidation out{.through = current_};
    bool const        probes = consumer == ChangeConsumer::Probes;
    for (auto revision = cursor.revision; revision < current_.revision; ++revision) {
        auto const& changes = (*ring_)[revision % depth];
        if (!probes && !changes.casters)
            continue;
        if (changes.unknown_bounds || (probes && (changes.materials || changes.lights || changes.environment || changes.unbounded_shadows)))
            return full();
        if (probes)
            out.shadow_range = std::max(out.shadow_range, changes.shadow_range);
        for (auto const& footprint : std::span(changes.footprints).first(changes.count)) {
            if (!probes && !footprint.caster)
                continue;
            if (out.count == out.regions.size())
                return full();
            out.regions[out.count++] = footprint.bounds;
        }
    }
    return out;
}
} // namespace tajs::scene
