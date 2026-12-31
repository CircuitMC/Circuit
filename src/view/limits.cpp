// SPDX-License-Identifier: AGPL-3.0-only
// Bounds on what one connection can make the session loop do. Input beyond
// them is ignored, corrected or ends its own connection. It never leaves the
// loop as an exception, which would stop the server.
#include "limits.hpp"
#include "sessions.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using net::ConnId;
namespace input = server::intent;

// Decoding work of item components per turn, in the units of
// ComponentCodec::read. A unit costs a fraction of a microsecond.
constexpr std::size_t client_work = 1u << 17, shared_work = 1u << 18;
// Bytes that cost as much to check and copy as one unit. The limits above
// are 8 and 16 MiB of plain data.
constexpr std::size_t unit_bytes = 64;
// Answering one suggestion request, which walks the command tree and filters a
// registry of up to 1500 names, plus one unit per byte of its text. That leaves
// a client 32 short requests per turn and all of them 64. A keyboard makes
// fewer than two.
constexpr std::size_t suggestion_work = 1u << 12;
// Using an item reads its components again: the recipes of a knowledge book,
// the effects of a food, the contents of a box or the name in an anvil. So
// many bytes cost one unit, which lets the largest stack be used once per turn
// and one of 16 KiB 64 times. Stacks of up to small_components are free.
constexpr std::size_t used_bytes = 8;
static_assert(max_stack_components / used_bytes <= client_work);
// Item payloads and texts admitted between two world ticks, however many
// prefixes a freeze commits meanwhile. All commands of a tick share one log
// record of 64 MiB. The rest holds the fixed part of up to 65536 commands,
// their short texts and the storage writes.
constexpr std::size_t tick_payload = 24u << 20;
// A structure from a file can alone be larger than that.
constexpr std::size_t structure_payload = 40u << 20;
static_assert(contracts::editor::Template::max_bytes + (8u << 20) <= structure_payload);
// Component bytes sent in window contents at once, and how many of them a turn
// makes good again. A frame holds at most 2 MiB, and random data takes tens of
// milliseconds per MiB to compress. An opened chest with a shulker box of
// enchanted tools in each slot has about 100 KiB. A client that asks for more
// all the time gets 1.25 MiB per second and costs a few milliseconds per turn.
constexpr std::size_t client_components = 1u << 20, shared_components = 2u << 20;
constexpr std::size_t client_refill = 64u << 10, shared_refill = 128u << 10;
// Stacks this small are sent at once. Even a full window of them is far
// below the limits above.
constexpr std::size_t small_components = 1u << 10;

std::size_t weight(const server::WireStack& stack) { return stack.components.value_bytes(); }

std::size_t remaining(std::size_t used, std::size_t limit) { return limit - std::min(used, limit); }

// The raw damage component (type 3) of a stack must agree with its wear. The
// codec refuses any other stack, and it runs after the tick has been executed.
// Such a stack is shown as the bare item.
void drop_contradiction(server::WireStack& stack) {
    if (std::ranges::none_of(stack.components.added(), [](const auto& part) { return part.type == 3; })) return;
    const auto* tables = protocol::ContentTables::for_protocol(stack.components.protocol());
    const auto name = tables ? tables->item_name(stack.item) : std::nullopt;
    const auto item = name ? gameplay::items::by_name(*name) : std::nullopt;
    if (item && std::in_range<std::uint16_t>(stack.damage) &&
        gameplay::items::valid_damage({*item, 1, static_cast<std::uint16_t>(stack.damage), stack.components})) return;
    stack.damage = 0;
    stack.components = {};
}

// A container filled by the rules can exceed the limit of its contents.
void drop_excess(server::WireStack& stack) {
    if (weight(stack) > max_stack_components) stack.components = {};
    drop_contradiction(stack);
}
} // namespace

std::size_t Sessions::work_allowance(const Client& client) const {
    return std::min(remaining(client.turn_work, client_work), remaining(turn_work_, shared_work));
}

void Sessions::spend_work(Client& client, std::size_t work, std::size_t bytes) {
    work += bytes / unit_bytes;
    client.turn_work += work;
    turn_work_ += work;
}

// A request without room gets an empty answer. The client shows no list until
// its next key, when it asks again.
bool Sessions::may_suggest(Client& client, std::size_t text) {
    const auto work = suggestion_work + text;
    if (work_allowance(client) < work) return false;
    spend_work(client, work, 0);
    return true;
}

// Component bytes that the rules read again for one use of a station. Its
// result follows every click, button and typed letter.
std::size_t Sessions::station_bytes(const Player& player, const server::Intent& intent, const runtime::Engine& engine) const {
    const auto* click = std::get_if<input::ContainerClick>(&intent);
    if (!click && !std::holds_alternative<input::RenameItem>(intent) && !std::holds_alternative<input::ContainerButton>(intent)) return 0;
    const auto& window = clients_.at(player.id).window;
    // Containers, a lectern and a trader compute nothing from the components.
    if (window) {
        constexpr int plain[]{0, 1, 2, 3, 4, 5, 6, 16, 17, 19, 20};
        if (window->cart.value || window->merchant.value || std::ranges::contains(plain, window->menu)) return 0;
    } else if (!click || click->slot < 0 || click->slot > 4) return 0;
    const auto inventory = inventory_at(engine, player.key());
    if (!inventory) return 0;
    std::size_t bytes = inventory->cursor.components.value_bytes();
    const auto add = [&](const auto& stacks) { for (const auto& item : stacks) bytes += item.components.value_bytes(); };
    if (!window) add(std::span(inventory->slots).subspan(1, 4));
    else {
        add(inventory->table);
        add(inventory->cutter);
        add(inventory->smith);
        add(inventory->grind);
        add(inventory->loom);
        add(inventory->anvil);
        add(inventory->enchant);
        add(inventory->cartography);
        // A quick move brings a stack from the player's part of the window.
        if (const int own = click ? click->slot - window->leading + 9 : 0; own >= 9 && own < offhand_slot)
            bytes += inventory->slots[static_cast<std::size_t>(own)].components.value_bytes();
    }
    return bytes;
}

bool Sessions::may_use(const Player& player, const server::Intent& intent, const runtime::Engine* engine) {
    auto& client = clients_.at(player.id);
    std::size_t bytes = 0;
    const auto held = [&](std::int32_t hand) {
        const auto slot = hand == 1 ? offhand_slot : static_cast<std::uint8_t>(hotbar_first + player.held);
        bytes = client.tool(slot).components.value_bytes();
    };
    if (const auto* use = std::get_if<input::Use>(&intent)) held(use->hand);
    else if (const auto* on = std::get_if<input::UseOn>(&intent)) held(on->hand);
    else if (const auto* touched = std::get_if<input::Interact>(&intent)) held(touched->hand);
    else if (const auto* dig = std::get_if<input::Dig>(&intent); dig && !dig->status) held(0);
    else if (engine && avatars()) bytes = station_bytes(player, intent, *engine);
    if (bytes <= small_components) return true;
    // Several of the largest stacks together still get one turn for themselves.
    const auto work = std::min(bytes / used_bytes, client_work);
    if (work_allowance(client) < work) return false;
    spend_work(client, work, 0);
    return true;
}

// Recorded on both official releases: each chat message or command adds 20,
// each tick takes 1 away, and 200 or more end the connection. Operators only
// escape the end, not the count.
void Sessions::count_chat(ConnId id) {
    auto& sum = clients_.at(id).chatter;
    sum += std::min<std::uint32_t>(20, UINT32_MAX - sum);
}

bool Sessions::chats_too_much(const Player& player) const {
    return clients_.at(player.id).chatter >= 200 && !permission(player);
}

bool Sessions::payload_fits(std::size_t bytes, std::size_t copies) const {
    return !copies || bytes <= remaining(payload_, tick_payload) / copies;
}

bool Sessions::reserve_payload(std::size_t bytes, std::size_t copies) {
    if (!payload_fits(bytes, copies)) return false;
    payload_ += bytes * copies;
    return true;
}

bool Sessions::reserve_edit(const EditEditor& edit) {
    const auto text = editor::encode(edit.cell).size() + edit.refused_name.size();
    const auto file = edit.offered ? edit.offered->bytes() : 0;
    if (text > remaining(payload_, tick_payload) || (file && text + file > remaining(payload_, structure_payload))) return false;
    payload_ += text + file;
    return true;
}

bool Sessions::may_show(Client& client, std::size_t bytes) {
    if (bytes <= small_components) return true;
    // The first large stack after a pause always fits, so each one arrives.
    if ((client.shown && bytes > remaining(client.shown, client_components)) ||
        (shown_ && bytes > remaining(shown_, shared_components))) return false;
    client.shown += bytes;
    shown_ += bytes;
    return true;
}

server::WireStack observed_stack(server::WireStack stack) {
    if (weight(stack) > observed_components) stack.components = {};
    drop_contradiction(stack);
    return stack;
}

bool Sessions::send_slot(ConnId id, Client& client, std::int32_t window, std::int32_t state, int slot,
                         server::WireStack item, net::Outbox& out) {
    drop_excess(item);
    if (!may_show(client, weight(item))) return false;
    if (slot == player_slots && !window) out.send(id, wire_.cursor_item(item));
    else out.send(id, wire_.container_slot(window, state, static_cast<std::int16_t>(slot), item));
    return true;
}

std::vector<std::size_t> Sessions::send_contents(ConnId id, Client& client, std::int32_t window, std::int32_t state,
                                                 std::vector<server::WireStack> slots, server::WireStack carried,
                                                 net::Outbox& out) {
    std::vector<std::size_t> later;
    if (!window) client.postponed.clear();
    std::size_t total = 0;
    for (auto& item : slots) {
        drop_excess(item);
        total += weight(item);
    }
    drop_excess(carried);
    total += weight(carried);
    if (total > client_components || !may_show(client, total)) {
        const auto strip = [&](server::WireStack& item, std::size_t index) {
            if (weight(item) <= small_components) return;
            item.components = {};
            later.push_back(index);
            if (!window) client.postponed.insert(static_cast<int>(index));
        };
        for (std::size_t i = 0; i < slots.size(); ++i) strip(slots[i], i);
        strip(carried, slots.size());
    }
    out.send(id, wire_.container_content(window, state, slots, carried));
    return later;
}

// The names of a map share one packet, which repeats while a marker moves.
// When they are too large, the client sees the longer ones as unnamed.
void Sessions::limit_names(std::vector<gameplay::MapMarker>& markers) {
    constexpr std::size_t map_names = 64 * small_components;
    std::size_t total = 0;
    for (const auto& m : markers) total += m.label.bytes().size();
    if (total <= map_names) return;
    for (auto& m : markers) if (m.label.bytes().size() > small_components) m.label = {};
}

bool Sessions::send_offers(ConnId id, Client& client, std::int32_t window, const VillageProfile& profile, int standing,
                           unsigned hero, bool regular, net::Outbox& out) {
    if (!profile.valid()) return true; // nothing a client could show
    std::size_t total = 0, bare = 0;
    for (const auto& offer : profile.offers)
        for (const auto* item : {&offer.buy, &offer.second, &offer.sell}) {
            const auto bytes = item->components.value_bytes();
            total += bytes;
            if (bytes <= small_components) bare += bytes;
        }
    // The offers share one packet. When they do not fit, the client sees the
    // larger stacks without components. The rules still compare them in full.
    const bool excess = total > client_components;
    if (!may_show(client, excess ? bare : total)) return false;
    const auto encode = [&](bool plain) {
        out.send(id, wire_.merchant_offers(window, profile, standing, [&](const ItemStack& item) {
            auto shown = stack(item);
            drop_contradiction(shown);
            if (plain || (excess && weight(shown) > small_components)) shown.components = {};
            return shown;
        }, hero, regular));
    };
    try {
        encode(false);
    } catch (const std::exception& e) {
        if (!tolerate(e, "the offers of a trader")) throw;
        try {
            encode(true);
        } catch (const std::exception& again) {
            if (!tolerate(again, "the offers of a trader", "They are not shown.")) throw;
        }
    }
    return true;
}

void Sessions::end_turn() {
    for (auto& [_, client] : clients_) {
        client.turn_work = 0;
        client.shown -= std::min(client.shown, client_refill);
        // Whether the official count falls while the world is frozen has not
        // been recorded. It does here, so that a freeze does not end a slow
        // talk.
        if (client.chatter) --client.chatter;
    }
    turn_work_ = 0;
    shown_ -= std::min(shown_, shared_refill);
}

// Removing a player and its tickets cannot be refused. Keep the group in
// order for a later turn when the queue is full.
void Sessions::release(DimensionId world, std::vector<CommandBody> group) {
    releases_.emplace_back(world, std::move(group));
    settle_releases();
}

void Sessions::settle_releases() {
    while (!releases_.empty() && commands_.can_admit(releases_.front().second.size())) {
        for (auto& body : releases_.front().second) (void)commands_.admit(std::move(body), releases_.front().first);
        releases_.pop_front();
    }
}

// The command queue has no room at all. Undo what the client predicted,
// as for any other refused input.
void Sessions::refuse(Player& p, const server::Intent& intent, net::Outbox& out) {
    auto& client = clients_.at(p.id);
    if (std::holds_alternative<input::Move>(intent)) client.correction |= avatars();
    else if (const auto* dig = std::get_if<input::Dig>(&intent)) {
        if (dig->status >= 0 && dig->status <= 2) client.acknowledgements.push_back(dig->sequence);
    }
    else if (const auto* use = std::get_if<input::UseOn>(&intent)) client.acknowledgements.push_back(use->sequence);
    else if (const auto* item = std::get_if<input::Use>(&intent)) client.acknowledgements.push_back(item->sequence);
    else if (std::holds_alternative<input::HeldSlot>(intent)) out.send(p.id, wire_.set_held_slot(p.held));
    if (client.window) client.window->resync = true;
    else client.resync = true;
}
} // namespace circuit::view
