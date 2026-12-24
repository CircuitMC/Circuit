// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_schedule.hpp"
#include <algorithm>
#include <vector>

namespace circuit::server::anvil {
using gameplay::FunctionSchedule;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

std::expected<FunctionSchedule, std::string> read_schedule(const Tag& list) {
    if (list.type() != TagType::list || (!list.items().empty() && list.element() != TagType::compound))
        return std::unexpected("not a list of compounds");
    if (list.items().size() > contracts::max_scheduled_functions) return std::unexpected("too many entries");
    std::vector<FunctionSchedule::Entry> entries;
    for (const auto& item : list.items()) {
        const auto* time = item.find("TriggerTime");
        const auto* call = item.find("Callback");
        const auto* type = call && call->type() == TagType::compound ? call->find("Type") : nullptr;
        const auto* name = type ? call->find("Name") : nullptr;
        if (!time || time->type() != TagType::long_ || !name || type->type() != TagType::string || name->type() != TagType::string)
            return std::unexpected("malformed entry");
        const bool tag = type->text() == "minecraft:function_tag";
        if (!tag && type->text() != "minecraft:function") return std::unexpected("unknown callback " + std::string(type->text()));
        // A time in the past is due at once, like time zero.
        entries.push_back({std::max<std::int64_t>(0, time->integer()), tag, std::string(name->text())});
    }
    std::ranges::stable_sort(entries, {}, &FunctionSchedule::Entry::due);
    auto result = FunctionSchedule::restore(std::move(entries));
    if (!result) return std::unexpected("invalid or duplicate entry");
    return std::move(*result);
}

Tag write_schedule(const FunctionSchedule& schedule) {
    // An empty list has no element type, as the official servers save it.
    auto list = Tag::list(schedule.empty() ? TagType::end : TagType::compound);
    for (const auto& entry : schedule.entries()) {
        auto call = Tag::compound();
        call.set("Name", Tag::string(entry.id));
        call.set("Type", Tag::string(entry.tag ? "minecraft:function_tag" : "minecraft:function"));
        auto item = Tag::compound();
        item.set("Callback", std::move(call));
        item.set("Name", Tag::string((entry.tag ? "#" : "") + entry.id));
        item.set("TriggerTime", Tag::long_(entry.due));
        list.push(std::move(item));
    }
    return list;
}
} // namespace circuit::server::anvil
