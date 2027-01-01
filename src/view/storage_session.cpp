// SPDX-License-Identifier: AGPL-3.0-only
#include "../server/implicit_block_data.hpp"
#include "sessions.hpp"
#include "avatar.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "data_command.hpp"
#include "entity_data.hpp"
#include "storage_command.hpp"
#include "../server/command_target.hpp"
#include "../server/command_data.hpp"
#include "../server/functions.hpp"
#include <stdexcept>

namespace circuit::view {
using namespace command_feedback;
using namespace contracts;

void Sessions::data_storage(Player& sender, std::string_view text, std::span<const std::string_view> words,
                            const server::CommandSource& source, net::Outbox& out) {
    if (!scores_ || permission(sender) < 2 || !config_.command_help) return;
    const auto lookup = [&](std::span<const std::string_view> origin, std::string_view key)
        -> std::expected<Tag, CommandError> {
        const auto fail = [](std::string reason) { return std::unexpected(CommandError{translated(std::move(reason))}); };
        const auto unavailable = [] {
            return std::unexpected(CommandError{Tag::string("Storage source is unavailable.")});
        };
        const auto& engine = source.engine;
        if (origin.front() == "block") {
            const auto pos = server::container_position(origin.subspan(1), source, commands_);
            if (!pos) return unavailable();
            const auto state = engine.block(source.level, *pos);
            if (!state && state.error() == ErrorCode::unloaded_chunk) return fail("argument.pos.unloaded");
            if (!state) return unavailable();
            const auto box = engine.block_entity(source.level, *pos);
            if (!box) return unavailable();
            if (!*box) {
                if (auto root = server::implicit_block_data(*state, *pos, wire_.protocol() == 772)) return std::move(*root);
                return fail("commands.data.block.invalid");
            }
            if ((*box)->kind != state->type()) return unavailable();
            auto root = block_data_source(**box, *state, *pos, tables_, wire_);
            if (!root) return unavailable();
            server::apply_container_variant(*root, *state);
            return std::move(*root);
        }
        if (!player_data_commands(*config_.command_help)) return unavailable();
        const auto target = origin[1];
        if (entity_data_commands(*config_.command_help)) {
            auto actor = resolve_data_entity(target, sender.position, source, commands_, tables_);
            if (actor) {
                if (!*actor) return fail("argument.entity.notfound.entity");
                auto root = entity_data_source(**actor, key, bundle_, tables_, wire_, palette());
                if (!root) return unavailable();
                return std::move(*root);
            }
            using Error = server::EntityTargetError;
            if (actor.error() == Error::too_many)
                return std::unexpected(CommandError{translated("argument.entity.toomany"), 0});
            if (actor.error() != Error::not_applicable) return unavailable();
        }
        if (key.empty()) return unavailable();
        if (target.starts_with('@') && !server::valid_player_selector(target, false) &&
            server::valid_player_selector(target, true))
            return std::unexpected(CommandError{translated("argument.entity.toomany"), 0});
        auto* player = command_target(sender, target);
        if (!player || !current_roster(*player)) return fail("argument.entity.notfound.entity");
        const auto inventory = command_inventory(*player, engine, true);
        if (!inventory) return unavailable();
        const auto& client = clients_.at(player->id);
        const bool settled = (entity_reads_ready(source, commands_) || standing_still(*player, engine)) && !client.moving &&
                             !client.correction && !player->awaiting_position;
        auto root = player_data_source(*inventory, player->held, settled, key, tables_, wire_);
        if (!root && settled)
            return std::unexpected(CommandError{translated("arguments.nbtpath.nothing_found", strings({key}))});
        if (!root) return unavailable();
        return std::move(*root);
    };

    const auto busy = [&] { score_reply(sender.id, out, "Storage command capacity exceeded", true); };
    if (score_requests_.size() >= score_reply_limit) return busy();
    if (placement_storage_) {
        if (words.size() < 3 || words[1] != "get")
            return score_reply(sender.id, out, "Placement results are pending. Retry after publication.", true);
        if (storage_bytes_ + text.size() > gameplay::CommandStore::max_bytes) return busy();
        storage_bytes_ += text.size();
        return read_hud(sender.id, StorageRead{std::string(text)}, out);
    }
    const bool modern = bundle_.protocol == 772;
    const auto& values = pending_storage_ ? *pending_storage_ : storage_;
    auto answer = storage_command(text, words, modern, values, lookup);
    auto reply = storage_message(text, answer);

    // Bound queued replies and the retained immutable values of every
    // admission, including a frozen prefix that has already been sent.
    constexpr auto limit = gameplay::CommandStore::max_bytes;
    const auto frozen = prefix_ ? prefix_->storage_bytes : 0;
    if (reply.size() + storage_bytes_ > limit) return busy();
    if (answer && answer->write) {
        auto& write = *answer->write;
        const auto size = write.value.bytes().size() + (answer->live ? answer->live->bytes().size() : 0);
        if (storage_bytes_ + frozen + size + reply.size() > limit || !commands_.can_admit(1)) return busy();
        if (!pending_storage_) pending_storage_ = storage_;
        if (!pending_storage_->apply(write, answer->live)) {
            if (storage_requests_.empty()) pending_storage_.reset();
            return busy();
        }
        storage_requests_.push_back({commands_.next_admission(), write, std::move(answer->live)});
        if (!commands_.admit(std::move(write))) throw std::logic_error("storage admission preflight changed");
        storage_bytes_ += size;
    }
    storage_bytes_ += reply.size();
    read_hud(sender.id, std::move(reply), out);
}

Sessions::StorageReply Sessions::storage_message(
    std::string_view text, const std::expected<StorageAnswer, command_feedback::CommandError>& answer) const {
    const bool modern = bundle_.protocol == 772;
    StorageReply reply;
    if (answer) reply.message = wire_.system_chat(answer->message);
    else if (answer.error().reason.type() == TagType::string)
        reply.message = wire_.system_chat(protocol::nbt::colored_text(answer.error().reason.text(), "red"));
    else {
        const auto feedback = diagnostic(text, answer.error(), modern);
        reply.message = wire_.system_chat(feedback.message);
        if (feedback.context) reply.context = wire_.system_chat(*feedback.context);
    }
    return reply;
}

void Sessions::read_storage(std::optional<net::ConnId> peer, const StorageRead& read, net::Outbox& out) {
    storage_bytes_ -= read.text.size();
    if (!peer || !players_.contains(*peer)) return;
    const auto words = server::command_words(read.text);
    if (words.size() < 3 || words[0] != "data" || words[1] != "get" || words[2] != "storage")
        throw std::logic_error("unexpected deferred storage command");
    const auto result = storage_command(read.text, words, bundle_.protocol == 772, storage_, {});
    const auto reply = storage_message(read.text, result);
    out.send(*peer, reply.message);
    if (!reply.context.empty()) out.send(*peer, reply.context);
}

void Sessions::storage_commit(const runtime::StorageUpdate& update) {
    const auto* owned = !storage_requests_.empty() && storage_requests_.front().admission == update.admission
        ? &storage_requests_.front() : nullptr;
    const auto result = owned ? storage_.apply(update.command, owned->live) : storage_.apply(update.command);
    if (result != update.result) throw std::logic_error("storage projection diverged");
    if (!owned) return;
    storage_bytes_ -= update.command.value.bytes().size() + (owned->live ? owned->live->bytes().size() : 0);
    storage_requests_.pop_front();
    if (storage_requests_.empty()) pending_storage_.reset();
}
} // namespace circuit::view
