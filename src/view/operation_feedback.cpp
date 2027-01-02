// SPDX-License-Identifier: AGPL-3.0-only
#include "operation_feedback.hpp"
#include "command_feedback.hpp"
#include "../gameplay/rider_stack.hpp"
#include <circuit/gameplay/operation_fault.hpp>
#include <circuit/runtime/engine.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <format>

namespace circuit::view::command_feedback {
using namespace contracts;
using gameplay::OperationFault;
using gameplay::PlacementStatus;
namespace {

Tag failed(Tag reason) { return red_line(std::move(reason)); }

struct Replies {
    const gameplay::PlacementResult& result;
    const OperationLabels& labels;
    bool modern;
    const Language* language;

    [[nodiscard]] bool done() const { return result.status == PlacementStatus::placed; }
    [[nodiscard]] OperationFault fault() const { return static_cast<OperationFault>(result.operation->fault); }
    [[nodiscard]] double number(std::size_t i) const { return i < result.operation->numbers.size() ? result.operation->numbers[i] : 0; }
    [[nodiscard]] Tag integer(std::size_t i) const { return Tag::int_(static_cast<std::int32_t>(number(i))); }
    [[nodiscard]] Tag value() const { return Tag::int_(result.value(false)); }
    [[nodiscard]] Tag say(std::string key, std::vector<Tag> args = {}) const {
        return typed_arguments(std::move(key), std::move(args), modern);
    }
    [[nodiscard]] Tag refuse(std::string key, std::vector<Tag> args = {}) const {
        return failed(say(std::move(key), std::move(args)));
    }
    [[nodiscard]] Tag name(std::size_t i = 0) const { return i < labels.names.size() ? labels.names[i] : Tag::string(""); }

    // Refusals that every operation shares.
    [[nodiscard]] Tag common() const {
        switch (fault()) {
        case OperationFault::missing: return refuse("argument.entity.notfound.entity");
        case OperationFault::full: return protocol::nbt::colored_text("Server limit reached", "red");
        case OperationFault::unloaded: return refuse("argument.pos.unloaded");
        case OperationFault::outside: return refuse("argument.pos.outofworld");
        default: return protocol::nbt::colored_text("Not supported for this target", "red");
        }
    }

    Tag operator()(const EditTags& op) const {
        const std::string key = op.remove ? "commands.tag.remove." : "commands.tag.add.";
        if (done())
            return op.targets.size() == 1 ? say(key + "success.single", {Tag::string(op.name), name()})
                                          : say(key + "success.multiple", {Tag::string(op.name),
                                                Tag::int_(static_cast<std::int32_t>(op.targets.size()))});
        return fault() == OperationFault::unchanged ? refuse(key + "failed") : common();
    }
    Tag operator()(const RandomAction& op) const {
        using Kind = RandomAction::Kind;
        if (!done()) return common();
        switch (op.kind) {
        case Kind::value: return say("commands.random.sample.success", {value()});
        case Kind::roll: return say("commands.random.roll", {name(), value(), Tag::int_(op.first), Tag::int_(op.last)});
        case Kind::reset: return say("commands.random.reset.success", {Tag::string(op.sequence)});
        default: return say("commands.random.reset.all.success", {value()});
        }
    }
    Tag operator()(const RunCommand&) const { return common(); }
    Tag operator()(const ClientLoading&) const { return common(); }
    Tag operator()(const DifficultyLock&) const { return common(); } // only a packet asks for it
    Tag operator()(const EditEntity&) const {
        return done() ? say("commands.data.entity.modified", {name()}) : common();
    }
    // The label of the stack follows the name of a lone target.
    Tag operator()(const SetActorItem& op) const {
        if (done())
            return value().integer() == 1 ? say("commands.item.entity.set.success.single", {name(), name(1)})
                 : labels.names.size() > 1 ? say("commands.item.entity.set.success.multiple", {value(), name(1)})
                                           : say("commands.item.entity.set.success.multiple", {value()});
        return fault() == OperationFault::unchanged ?
            refuse("commands.item.target.no_changed.known_item", {name(1), Tag::int_(op.slot)}) : common();
    }
    Tag operator()(const SummonData& op) const {
        if (labels.success) return *labels.success;
        if (done()) {
            auto kind = Tag::compound();
            // A dropped item without a stack is named after it all the same.
            if (op.kind == "minecraft:item") kind.set("translate", Tag::string("block.minecraft.air"));
            else kind.set("translate", Tag::string("entity." + op.kind.substr(0, op.kind.find(':')) + '.' + op.kind.substr(op.kind.find(':') + 1)));
            return say("commands.summon.success", {std::move(kind)});
        }
        if (fault() == OperationFault::uuid) return refuse("commands.summon.failed.uuid");
        if (fault() == OperationFault::unloaded) return refuse("commands.summon.failed");
        if (fault() == OperationFault::unsupported) return protocol::nbt::colored_text("Not supported in the data of this entity", "red");
        return common();
    }
    Tag operator()(const ScheduleFunction& op) const {
        if (done())
            return say(op.tag ? "commands.schedule.created.tag" : "commands.schedule.created.function",
                       {Tag::string(op.id), Tag::int_(op.delay), Tag::long_(static_cast<std::int64_t>(number(0)))});
        return fault() == OperationFault::same_tick ? refuse("commands.schedule.same_tick") : common();
    }
    Tag operator()(const ClearSchedule& op) const {
        if (done()) return say("commands.schedule.cleared.success", {value(), Tag::string((op.tag ? "#" : "") + op.id)});
        return refuse("commands.schedule.cleared.failure", {Tag::string(labels.typed)});
    }
    Tag operator()(const RideAction& op) const {
        if (done()) return op.vehicle ? say("commands.ride.mount.success", {name(0), name(1)})
                                      : say("commands.ride.dismount.success", {name(0), name(2)});
        switch (fault()) {
        case OperationFault::already_riding: return refuse("commands.ride.already_riding", {name(0), name(2)});
        case OperationFault::not_riding: return refuse("commands.ride.not_riding", {name(0)});
        case OperationFault::ride_player: return refuse("commands.ride.mount.failure.cant_ride_players");
        case OperationFault::ride_loop: return refuse("commands.ride.mount.failure.loop");
        case OperationFault::ride_dimension: return refuse("commands.ride.mount.failure.wrong_dimension");
        default: return common();
        }
    }
    Tag operator()(const SetAttribute& op) const {
        using enum SetAttribute::Write;
        const auto key = [&] { return translated("attribute.name." + std::string(attribute_name(op.attribute))); };
        const auto id = [&] { return Tag::string(op.modifier); };
        if (done()) {
            const std::string root = "commands.attribute.";
            switch (op.write) {
            case base_set: return say(root + "base_value.set.success", {key(), plain_name(name()), Tag::double_(op.amount)});
            case base_reset: return say(root + "base_value.reset.success", {key(), plain_name(name()), Tag::double_(number(0))});
            case modifier_add: return say(root + "modifier.add.success", {id(), key(), plain_name(name())});
            case modifier_remove: return say(root + "modifier.remove.success", {id(), key(), plain_name(name())});
            }
        }
        switch (fault()) {
        case OperationFault::attribute_entity: return refuse("commands.attribute.failed.entity", {plain_name(name())});
        case OperationFault::attribute_none: return refuse("commands.attribute.failed.no_attribute", {plain_name(name()), key()});
        case OperationFault::modifier_present:
            return refuse("commands.attribute.failed.modifier_already_present", {id(), key(), plain_name(name())});
        case OperationFault::modifier_none:
            return refuse("commands.attribute.failed.no_modifier", {key(), plain_name(name()), id()});
        default: return common();
        }
    }
    Tag operator()(const EnchantAction& op) const {
        if (done()) {
            auto title = labels.enchantment ? *labels.enchantment :
                translated("enchantment.minecraft." + op.enchantment.substr(op.enchantment.find(':') + 1));
            if (!title.find("color")) title.set("color", Tag::string(op.enchantment.ends_with("_curse") ? "red" : "gray"));
            if (number(0) != 1 || op.level != 1) {
                auto parts = Tag::list(TagType::compound);
                auto space = Tag::compound();
                space.set("", Tag::string(" "));
                parts.push(std::move(space));
                parts.push(translated("enchantment.level." + std::to_string(op.level)));
                title.set("extra", std::move(parts));
            }
            if (op.targets.size() == 1) return say("commands.enchant.success.single", {std::move(title), name()});
            return say("commands.enchant.success.multiple",
                       {std::move(title), Tag::int_(static_cast<std::int32_t>(op.targets.size()))});
        }
        const bool refused = fault() == OperationFault::enchant_item || fault() == OperationFault::enchant_empty ||
                             fault() == OperationFault::enchant_entity;
        if (!refused) return common();
        if (op.targets.size() != 1) return refuse("commands.enchant.failed");
        if (fault() == OperationFault::enchant_item) {
            const auto* info = gameplay::items::info(static_cast<std::uint16_t>(number(0)));
            const auto id = info ? info->name.substr(info->name.find(':') + 1) : std::string_view{};
            return refuse("commands.enchant.failed.incompatible", {Tag::string(english("item", id))});
        }
        return refuse(fault() == OperationFault::enchant_empty ? "commands.enchant.failed.itemless" : "commands.enchant.failed.entity",
                      {Tag::string(plain(name()))});
    }
    Tag operator()(const DamageAction& op) const {
        if (done()) return say("commands.damage.success", {Tag::float_(op.amount), name()});
        return fault() == OperationFault::invulnerable ? refuse("commands.damage.invulnerable") : common();
    }
    Tag operator()(const CloneAction&) const {
        if (done()) return say("commands.clone.success", {value()});
        switch (fault()) {
        case OperationFault::overlap: return refuse("commands.clone.overlap");
        case OperationFault::unchanged: return refuse("commands.clone.failed");
        case OperationFault::too_big: return refuse("commands.clone.toobig", {integer(0), integer(1)});
        default: return common();
        }
    }
    // The planner answers for movements, together with those of players.
    Tag operator()(const MoveActors&) const { return done() ? say("commands.rotate.success", {name()}) : common(); }
    Tag operator()(const FillBlocks& op) const {
        const std::string key = op.single ? "commands.setblock." : "commands.fill.";
        if (done()) {
            if (!op.single) return say(key + "success", {value()});
            return say(key + "success", {Tag::int_(op.first.x), Tag::int_(op.first.y), Tag::int_(op.first.z)});
        }
        if (fault() == OperationFault::too_big) return refuse(key + "toobig", {integer(0), integer(1)});
        return fault() == OperationFault::unchanged ? refuse(key + "failed") : common();
    }
    Tag operator()(const FillBiome&) const {
        if (done())
            return say("commands.fillbiome.success.count", {value(), integer(0), integer(1), integer(2), integer(3), integer(4), integer(5)});
        return fault() == OperationFault::too_big ? refuse("commands.fillbiome.toobig", {integer(0), integer(1)}) : common();
    }
    Tag operator()(const SpreadPlayers& op) const {
        const std::string form = op.teams ? "teams" : "entities";
        if (fault() == OperationFault::spread_height)
            return refuse("commands.spreadplayers.failed.invalid.height", {integer(0), integer(1)});
        if (!done() && fault() != OperationFault::spread_failed) return common();
        const auto distance = number(3);
        std::vector<Tag> args{integer(0), Tag::float_(static_cast<float>(number(1))), Tag::float_(static_cast<float>(number(2))),
                              Tag::string(std::isinf(distance) ? "Infinity" : std::format("{:.2f}", distance))};
        return done() ? say("commands.spreadplayers.success." + form, std::move(args))
                      : refuse("commands.spreadplayers.failed." + form, std::move(args));
    }

    [[nodiscard]] std::string english(std::string_view kind, std::string_view id) const {
        if (!language) return std::string(id);
        for (const auto prefix : {kind, std::string_view("block")})
            if (const auto it = language->find(std::string(prefix) + ".minecraft." + std::string(id)); it != language->end()) return it->second;
        return std::string(id);
    }
    // What a server console would show for a name.
    [[nodiscard]] std::string plain(const Tag& tag) const {
        if (tag.type() == TagType::string) return tag.text();
        std::string text;
        if (const auto* own = tag.find("text"); own && own->type() == TagType::string) text = own->text();
        else if (const auto* key = tag.find("translate"); key && key->type() == TagType::string) {
            const auto it = language ? language->find(key->text()) : Language::const_iterator{};
            text = language && it != language->end() ? it->second : key->text();
        }
        if (const auto* extra = tag.find("extra"))
            for (const auto& part : extra->items()) text += plain(part);
        return text;
    }
};
} // namespace

Tag typed_arguments(std::string key, std::vector<Tag> arguments, bool modern) {
    if (arguments.empty()) return translated(std::move(key));
    const auto type = arguments.front().type();
    const bool uniform = std::ranges::all_of(arguments, [&](const Tag& t) { return t.type() == type; });
    auto with = Tag::list(uniform ? type : TagType::compound);
    if (uniform && type == TagType::int_ && !modern) {
        std::vector<std::int32_t> values;
        for (const auto& a : arguments) values.push_back(static_cast<std::int32_t>(a.integer()));
        with = Tag::int_array(std::move(values));
    } else for (auto& a : arguments) {
        if (uniform || a.type() == TagType::compound) with.push(std::move(a));
        else {
            auto wrapped = Tag::compound();
            wrapped.set("", std::move(a));
            with.push(std::move(wrapped));
        }
    }
    auto result = Tag::compound();
    result.set("translate", Tag::string(std::move(key)));
    result.set("with", std::move(with));
    return result;
}

CommandError command_failure(const server::CommandFailure& failure, bool modern) {
    if (failure.key == "command.failed") {
        // An unexpected error of the official servers: its text is a hint.
        auto text = translated(failure.key);
        auto hover = Tag::compound();
        hover.set("action", Tag::string("show_text"));
        hover.set(modern ? "value" : "contents", Tag::string(std::get<std::string>(failure.arguments.front())));
        text.set(modern ? "hover_event" : "hoverEvent", std::move(hover));
        return {std::move(text), failure.cursor};
    }
    std::vector<Tag> arguments;
    for (const auto& a : failure.arguments)
        arguments.push_back(std::visit([]<class T>(const T& v) {
            if constexpr (std::same_as<T, std::int32_t>) return Tag::int_(v);
            else if constexpr (std::same_as<T, std::int64_t>) return Tag::long_(v);
            else if constexpr (std::same_as<T, float>) return Tag::float_(v);
            else if constexpr (std::same_as<T, double>) return Tag::double_(v);
            else return Tag::string(v);
        }, a));
    return {typed_arguments(failure.key, std::move(arguments), modern), failure.cursor};
}

OperationLabels operation_labels(const WorldOperation& op, std::string typed, const ActorName& name, const runtime::Engine& engine) {
    OperationLabels labels{{}, std::move(typed)};
    const auto add = [&](const BoundActor& actor) { labels.names.push_back(name(actor).value_or(Tag::string(""))); };
    const auto only = [&](const std::vector<BoundActor>& actors) { if (actors.size() == 1) add(actors.front()); };
    if (const auto* tags = std::get_if<EditTags>(&op)) only(tags->targets);
    else if (const auto* enchant = std::get_if<EnchantAction>(&op)) only(enchant->targets);
    else if (const auto* damage = std::get_if<DamageAction>(&op)) add(damage->target);
    else if (const auto* attribute = std::get_if<SetAttribute>(&op)) add(attribute->target);
    else if (const auto* item = std::get_if<SetActorItem>(&op)) add(item->targets.front());
    else if (const auto* edit = std::get_if<EditEntity>(&op)) add(edit->target);
    else if (const auto* ride = std::get_if<RideAction>(&op)) {
        add(ride->rider);
        if (ride->vehicle) add(*ride->vehicle);
        else labels.names.push_back(Tag::string(""));
        EntityId mount{};
        if (ride->rider.id.value) {
            (void)engine.visit_loaded_entities(ride->rider.level, [&](const gameplay::Entity& body) {
                if (body.jockey() == ride->rider.id || gameplay::detail::stacks::aboard(body, ride->rider.id)) mount = body.id;
                if (body.is_vehicle())
                    for (const auto& seat : body.vehicle_ride().read().seats)
                        if (seat.creature == ride->rider.id) mount = body.id;
            });
        } else if (const auto user = engine.player({ride->rider.high, ride->rider.low}); user && user->avatar)
            mount = user->avatar->vehicle;
        if (mount.value)
            if (const auto body = engine.entity(ride->rider.level, mount))
                add({mount, body->uuid.high, body->uuid.low, ride->rider.level});
    }
    return labels;
}

std::optional<Tag> operation_reply(const WorldOperation& op, const gameplay::PlacementResult& result,
                                   const OperationLabels& labels, bool modern, const Language* language) {
    if (!result.operation) return {};
    // Its own lines speak for it.
    if (std::holds_alternative<RunCommand>(op) && result.status == gameplay::PlacementStatus::placed) return {};
    return std::visit(Replies{result, labels, modern, language}, op);
}

Tag statement(const server::Statement& said, const ActorName& name, bool modern) {
    std::vector<Tag> words;
    for (const auto& word : said.with) {
        if (const auto* who = std::get_if<server::EntityTarget>(&word))
            words.push_back(name({who->id, who->uuid.high, who->uuid.low, who->dimension}).value_or(Tag::string("")));
        else if (const auto* phrase = std::get_if<server::Statement::Phrase>(&word)) words.push_back(translated(phrase->key));
        else if (const auto* text = std::get_if<std::string>(&word)) words.push_back(Tag::string(*text));
        else if (const auto* real = std::get_if<float>(&word)) words.push_back(Tag::float_(*real));
        else words.push_back(Tag::int_(std::get<std::int32_t>(word)));
    }
    return typed_arguments(said.key, std::move(words), modern);
}

std::optional<Tag> tag_list_reply(const server::TagAnswer& answer, const ActorName& name, bool modern) {
    const auto styled = [](std::string_view color, std::string text) {
        auto tag = Tag::compound();
        tag.set("color", Tag::string(std::string(color)));
        tag.set("text", Tag::string(std::move(text)));
        return tag;
    };
    const auto joined = [&] {
        if (answer.names.size() == 1) return styled("green", answer.names.front());
        auto parts = Tag::list(TagType::compound);
        for (const auto& text : answer.names) {
            if (!parts.items().empty()) parts.push(styled("gray", ", "));
            parts.push(styled("green", text));
        }
        auto list = Tag::compound();
        list.set("extra", std::move(parts));
        list.set("text", Tag::string(""));
        return list;
    };
    const auto count = Tag::int_(static_cast<std::int32_t>(answer.names.size()));
    if (answer.targets.size() == 1) {
        const auto& t = answer.targets.front();
        auto label = name({t.id, t.uuid.high, t.uuid.low, t.dimension});
        if (!label) return {};
        if (answer.names.empty()) return typed_arguments("commands.tag.list.single.empty", {std::move(*label)}, modern);
        return typed_arguments("commands.tag.list.single.success", {std::move(*label), count, joined()}, modern);
    }
    const auto targets = Tag::int_(static_cast<std::int32_t>(answer.targets.size()));
    if (answer.names.empty()) return typed_arguments("commands.tag.list.multiple.empty", {targets}, modern);
    return typed_arguments("commands.tag.list.multiple.success", {targets, count, joined()}, modern);
}
Tag function_schedule(const std::vector<std::string>& names) {
    if (names.size() == 1) return translated("commands.function.scheduled.single", strings({names.front()}));
    auto parts = Tag::list(protocol::nbt::TagType::compound);
    for (const auto& name : names) {
        if (!parts.items().empty()) parts.push(protocol::nbt::colored_text(", ", "gray"));
        auto text = Tag::compound();
        text.set("", Tag::string(name));
        parts.push(std::move(text));
    }
    auto list = Tag::compound();
    list.set("text", Tag::string(""));
    list.set("extra", std::move(parts));
    auto args = Tag::list(protocol::nbt::TagType::compound);
    args.push(std::move(list));
    return translated("commands.function.scheduled.multiple", std::move(args));
}

Tag function_error(const server::CommandReport::FunctionFailure& failure) {
    Tag arguments;
    if (!failure.arguments.empty()) {
        arguments = Tag::list(TagType::string);
        for (const auto& part : failure.arguments) arguments.push(Tag::string(part));
    }
    auto reason = translated(failure.key, std::move(arguments));
    if (failure.member.empty()) return red_line(std::move(reason));
    auto member = Tag::compound();
    member.set("", Tag::string(failure.member));
    auto context = Tag::list(TagType::compound);
    context.push(std::move(member));
    context.push(std::move(reason));
    return red_line(translated("commands.function.instantiationFailure", std::move(context)));
}
} // namespace circuit::view::command_feedback
