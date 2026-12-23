// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_caves.hpp"
#include "structure_template.hpp"
#include <circuit/protocol/codec.hpp>

namespace circuit::server::features {
namespace {
using namespace caves;

// Prepare external files once. Each orientation has relative offsets and
// palette indexes only. No pack or template references escape compilation.
struct Bone {
    Site delta;
    Slot state;
};
struct Shape {
    Site size;
    std::vector<Bone> cells;
};

using Turns = std::array<Shape, 4>;

Turns template_cells(const Compiler& c, const Json& id, std::size_t& capacity) {
    if (id.kind() != Kind::string || !protocol::valid_identifier(id.as_string()))
        unsupported("missing fossil template");
    const auto plan = load_template(c.bundle, c.packs, id.as_string());
    if (!plan || plan->cell_count() > capacity || plan->size.x > 32 || plan->size.z > 32)
        unsupported("fossil template");
    capacity -= plan->cell_count();
    Turns result;
    for (int i = 0; i < 4; ++i) {
        auto& shape = result[i];
        shape.size = plan->size;
        if (i & 1) std::swap(shape.size.x, shape.size.z);
        const Site origin{i == 1 || i == 2 ? shape.size.x - 1 : 0, 0,
                          i == 2 || i == 3 ? shape.size.z - 1 : 0};
        const auto writes = plan->place(c.bundle, contracts::DimensionId::overworld, origin,
                                        static_cast<TemplateRotation>(i), TemplateMirror::none);
        if (!writes) unsupported("fossil rotation");
        shape.cells.reserve(writes->size());
        for (const auto& write : *writes) {
            const auto block = Block::decode(write.state);
            if (!block) unsupported("fossil block");
            shape.cells.push_back({write.pos, c.plan.materials.add(*block)});
        }
    }
    return result;
}

struct FossilFilter {
    std::optional<float> integrity;
    std::map<std::string_view, Slot> substitutions;
    Names protected_blocks;

    FossilFilter(const Compiler& c, const Json& ref) {
        const auto data = ref.kind() == Kind::string ? c.resource("worldgen/processor_list", ref.as_string()) : ref;
        fields(data, 1);
        const auto& list = field(data, "processors");
        if (list.kind() != Kind::array || list.items().size() > 3) unsupported("fossil processors");
        int phase{};
        for (const auto& step : list.items()) {
            fields(step, 2);
            const auto& type = text(step, "processor_type");
            if (type == "minecraft:block_rot" && !phase) {
                integrity = chance(step, "integrity");
                phase = 1;
            } else if (type == "minecraft:rule" && phase < 2) {
                const auto& rules = field(step, "rules");
                if (rules.kind() != Kind::array || rules.items().empty() || rules.items().size() > 64)
                    unsupported("fossil rules");
                for (const auto& rule : rules.items()) {
                    fields(rule, 3);
                    const auto& from = object(rule, "input_predicate", 2);
                    expect(from, "predicate_type", "minecraft:block_match");
                    expect(object(rule, "location_predicate", 1), "predicate_type", "minecraft:always_true");
                    const auto target = c.state(field(rule, "output_state"));
                    const auto sources = c.names(field(from, "block"));
                    for (auto key : sources) substitutions.try_emplace(key, target);
                }
                phase = 2;
            } else if (type == "minecraft:protected_blocks" && phase < 3) {
                const auto& name = text(step, "value");
                if (!name.starts_with('#')) unsupported("fossil protection tag");
                protected_blocks = name == "#minecraft:features_cannot_replace" ?
                    protected_cells(c) : c.names(field(step, "value"));
                phase = 3;
            } else unsupported("unsupported fossil processor or order");
        }
    }

    void place(Window& view, Stream& rng, Site base, const Shape& form) const {
        // Both layers have their own palette selection, including the
        // single-palette case. Discarded cells still consume the rot draw.
        (void)rng.below(1);
        for (const auto& cell : form.cells) {
            view.consume();
            if (integrity && rng.unit() > *integrity) continue;
            const auto q = shift(base, cell.delta.x, cell.delta.y, cell.delta.z);
            if (protected_blocks.contains(view.at(q).name)) continue;
            const auto change = substitutions.find(view.plan.materials[cell.state].name);
            view.put(q, change == substitutions.end() ? cell.state : change->second);
        }
    }
};

struct Fossil {
    std::vector<std::pair<Turns, Turns>> pieces;
    FossilFilter skeleton, minerals;
    int holes;
    Fossil(const Compiler& c, const Json& data)
        : skeleton(c, field(data, "fossil_processors")), minerals(c, field(data, "overlay_processors")),
          holes(integer(data, "max_empty_corners_allowed", 0, 7)) {
        fields(data, 5);
        const auto& list = field(data, "fossil_structures");
        if (list.kind() != Kind::array || list.items().empty() || list.items().size() > 64)
            unsupported("fossil choices");
        const auto& overlays = array(data, "overlay_structures", list.items().size());
        std::size_t capacity = 65536;
        for (std::size_t i = 0; i < overlays.size(); ++i) {
            auto a = template_cells(c, list.items()[i], capacity);
            auto b = template_cells(c, overlays[i], capacity);
            if (a[0].size != b[0].size) unsupported("mismatched fossil overlay");
            pieces.emplace_back(std::move(a), std::move(b));
        }
    }

    bool operator()(Window& view, Site p, Stream& rng) const {
        const auto orientation = rng.below(4);
        const auto& pair = pieces[rng.below(static_cast<int>(pieces.size()))];
        const auto& shell = pair.first[orientation];
        const auto size = shell.size;
        Site base = shift(p, -size.x / 2, 0, -size.z / 2);
        int roof = p.y;
        for (int x = 0; x < size.x; ++x) for (int z = 0; z < size.z; ++z)
            roof = std::min(roof, view.top(shift(base, x, 0, z), Surface::ocean));
        base.y = std::max(view.plan.shape.min_y + 10, roof - 15 - rng.below(10));
        int empty{};
        for (int x : {0, size.x - 1}) for (int z : {0, size.z - 1}) for (int y : {0, size.y - 1}) {
            const auto& corner = view.at(shift(base, x, y, z));
            if ((corner.air || corner.fluid()) && ++empty > holes) return false;
        }
        skeleton.place(view, rng, base, shell);
        minerals.place(view, rng, base, pair.second[orientation]);
        return true;
    }
};
} // namespace

Action Compiler::fossils(std::string_view id, const Json& data) const {
    if (id != "minecraft:fossil") return {};
    return Fossil(*this, data);
}
} // namespace circuit::server::features
