// SPDX-License-Identifier: AGPL-3.0-only
#include "item_summon.hpp"
#include "summon_arguments.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::view {
using namespace contracts;
namespace {
// Two bounded compounds. Parse only fields that can be retained by the
// item command. In particular, never ignore components or repeated fields.
struct Fields {
    std::string_view text;

    void spaces() {
        while (text.starts_with(' ')) text.remove_prefix(1);
    }

    bool take(char c) {
        spaces();
        if (!text.starts_with(c)) return false;
        text.remove_prefix(1);
        return true;
    }

    std::string_view token(std::string_view separators) {
        spaces();
        const auto word = text.substr(0, text.find_first_of(separators));
        text.remove_prefix(word.size());
        return word;
    }

    bool number(std::int32_t& value) {
        return summon_arguments::timer(token(" ,}"), value);
    }

    // A list of three doubles. Unsuffixed integer tokens would form
    // another tag type. Signed zero is positive in both observed saves.
    bool component(double& value) {
        auto word = token(" ,]");
        if (word.ends_with('d') || word.ends_with('D')) word.remove_suffix(1);
        else if (!word.contains('.')) return false;
        const auto digits = word.substr(word.starts_with('-') ? 1 : 0);
        if (digits.empty() || digits.starts_with('.') || digits.ends_with('.') ||
            (digits.size() > 1 && digits.starts_with('0') && digits[1] != '.')) return false;
        const auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), value, std::chars_format::fixed);
        if (ec != std::errc{} || end != word.data() + word.size() || !std::isfinite(value)) return false;
        if (value == 0) value = 0;
        return true;
    }

    bool motion(Vec3& v) {
        return take('[') && component(v.x) && take(',') && component(v.y) && take(',') && component(v.z) && take(']');
    }

    bool stack(ItemStack& result, const protocol::ContentTables& tables) {
        if (!take('{')) return false;
        std::optional<std::uint16_t> item;
        std::int32_t count{};
        do {
            const auto name = token(" :");
            if (!take(':')) return false;
            if (name == "id" && !item) {
                if (!take('"')) return false;
                const auto end = text.find('"');
                if (end == std::string_view::npos) return false;
                std::string id(text.substr(0, end));
                text.remove_prefix(end + 1);
                if (!id.contains(':')) id.insert(0, "minecraft:");
                item = gameplay::items::by_name(id);
                if (!item || !tables.item_id(id)) return false;
            } else if (name == "count" && !count) {
                if (!number(count) || count <= 0) return false;
            } else return false;
        } while (take(','));
        if (!take('}') || !item || count > gameplay::items::max_stack(*item)) return false;
        if (!count) count = 1;
        result = {*item, static_cast<std::uint8_t>(count)};
        return true;
    }

    bool read(SpawnItem& item, const protocol::ContentTables& tables, bool allow_gravity) {
        if (!take('{')) return false;
        bool age{}, delay{}, velocity{}, gravity{};
        do {
            const auto name = token(" :");
            if (!take(':')) return false;
            if (name == "Item" && item.stack.empty()) {
                if (!stack(item.stack, tables)) return false;
            } else if (name == "PickupDelay" && !delay) {
                std::int32_t value{};
                if (!number(value) || value < 0 || value > gameplay::item_pickup_never) return false;
                item.pickup_delay = static_cast<std::uint16_t>(value);
                delay = true;
            } else if (name == "Age" && !age) {
                if (!number(item.age) || !gameplay::valid_item_age(item.age)) return false;
                age = true;
            } else if (name == "NoGravity" && allow_gravity && !gravity) {
                const auto value = token(" ,}");
                if (value != "1b" && value != "0b") return false;
                item.no_gravity = value == "1b";
                gravity = true;
            } else if (name == "Motion" && !velocity) {
                if (!motion(item.velocity)) return false;
                velocity = true;
            } else return false;
        } while (take(','));
        return take('}') && text.empty() && !item.stack.empty();
    }
};
} // namespace

std::optional<SpawnItem> item_summon(const VersionBundle& bundle, const protocol::ContentTables& tables,
                                     std::span<const std::string_view> arguments, DimensionId level, std::optional<Vec3> source) {
    const auto input = summon_arguments::parse(bundle, arguments, level, source);
    if (!input) return {};
    SpawnItem spawn{};
    spawn.position = input->position;
    spawn.command_summon = true;
    const bool allow_gravity = bundle.rules && bundle.rules->id == portal_rules;
    if (!Fields{input->data}.read(spawn, tables, allow_gravity)) return {};
    // The command queue also enforces the launch range for recorded input.
    return spawn;
}

} // namespace circuit::view
