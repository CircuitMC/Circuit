// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "village_label.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/bundle.hpp>
#include <circuit/gameplay/merchant.hpp>
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::view {
using namespace contracts;
using gameplay::BlockState;
using gameplay::BlockType;
namespace input = server::intent;

namespace {
struct Menu {
    int type;
    std::string_view title;
    std::uint8_t slots;
};

std::optional<Menu> menu(BlockState b, bool paired) {
    using namespace gameplay;
    if (is_crafting_table(b)) return Menu{12, "container.crafting", table_slots};
    if (is_stonecutter(b)) return Menu{24, "container.stonecutter", cutter_slots};
    if (is_smithing_table(b)) return Menu{21, "container.upgrade", smith_slots};
    if (is_grindstone(b)) return Menu{15, "container.grindstone_title", grind_slots};
    if (is_loom(b)) return Menu{18, "container.loom", loom_slots};
    if (is_anvil(b)) return Menu{8, "container.repair", anvil_slots};
    if (is_enchanting_table(b)) return Menu{13, "container.enchant", enchant_slots};
    if (is_cartography_table(b)) return Menu{23, "container.cartography_table", cartography_slots};
    if (b.is(BlockType::beacon)) return Menu{9, "container.beacon", beacon_slots};
    if (b.is(BlockType::lectern)) return Menu{17, "container.lectern", 1};
    if (b.is(BlockType::ender_chest)) return Menu{2, "container.enderchest", ender_slots};
    const auto count = container_size(b.type());
    switch (b.type()) {
    case BlockType::furnace: {
        constexpr Menu furnaces[]{{14, "container.furnace", 3}, {22, "container.smoker", 3}, {10, "container.blast_furnace", 3}};
        return furnaces[b.variant() % 3];
    }
    case BlockType::crafter: return Menu{7, "container.crafter", count};
    case BlockType::brewing_stand: return Menu{11, "container.brewing", count};
    case BlockType::barrel: return Menu{2, "container.barrel", count};
    case BlockType::shulker_box: return Menu{20, "container.shulkerBox", count};
    case BlockType::hopper: return Menu{16, "container.hopper", count};
    case BlockType::dispenser: return Menu{6, b.variant() == 1 ? "container.dropper" : "container.dispenser", count};
    case BlockType::chest: return paired ? Menu{5, "container.chestDouble", 54} : Menu{2, "container.chest", count};
    default: return {};
    }
}

std::vector<BlockPos> parts(const runtime::Engine& engine, DimensionId level, BlockState state, BlockPos at) {
    if (const auto dir = gameplay::chest_partner(state)) {
        const auto other = at.relative(*dir);
        const auto b = engine.block(level, other);
        if (b && gameplay::chest_partner(*b) == opposite(*dir) && b->facing() == state.facing() && b->variant() == state.variant()) {
            if (state.level() == static_cast<unsigned>(gameplay::blocks::ChestType::right)) return {at, other};
            return {other, at};
        }
    }
    return {at};
}

bool in_range(const Sessions::Player& p, BlockPos pos) {
    const auto dx = pos.x + 0.5 - p.position.x;
    const auto dy = pos.y + 0.5 - p.position.y;
    const auto dz = pos.z + 0.5 - p.position.z;
    return dx * dx + dy * dy + dz * dz <= 64;
}
} // namespace

std::pair<Vec3, Vec3> Sessions::throw_from(const Player& p, const PlayerMove* rotation) {
    constexpr double radians = std::numbers::pi / 180;
    const auto yaw = (rotation ? rotation->yaw : p.yaw) * radians;
    const auto pitch = (rotation ? rotation->pitch : p.pitch) * radians;
    const auto speed = 0.3 * std::cos(pitch);
    return {{p.position.x, p.position.y + (p.sneaking ? 0.97 : 1.32), p.position.z},
            {-std::sin(yaw) * speed, 0.1 - std::sin(pitch) * 0.3, std::cos(yaw) * speed}};
}

namespace {
constexpr std::int32_t horse_window = -1;
bool mount_window(const gameplay::Entity& body) {
    if (!gameplay::equine(body.kind) && body.kind != gameplay::EntityKind::camel) return false;
    const auto& p = body.mob().equipped().profile;
    return !body.returns && body.mob().health > 0 && !p.young() &&
           (body.kind == gameplay::EntityKind::camel || std::get<MountData>(p.data).tame);
}

bool cart_in_range(const Sessions::Player& p, const gameplay::Entity& e) {
    const auto dx = p.position.x - e.position.x;
    const auto dy = p.position.y - e.position.y;
    const auto dz = p.position.z - e.position.z;
    return (e.kind == gameplay::EntityKind::minecart || e.kind == gameplay::EntityKind::boat || mount_window(e)) &&
           dx*dx + dy*dy + dz*dz < 64.;
}
} // namespace

void Sessions::open_merchant(const Player& p, Client& c, const gameplay::PlayerInventory& inv,
                             const runtime::Engine& engine, net::Outbox& out) {
    const auto id = inv.merchant.read().target;
    if (!id.value || c.window) return;
    const auto merchant = cart_image(engine, {p.dimension, id});
    if (!merchant || !merchant->merchant_actor() ||
        merchant->mob().health <= 0.f || merchant->resident().sleeping || p.profile.game_mode == 3) {
        admit(PlayerMerchant{p.key(), id, PlayerMerchant::Action::close}, {p.id});
        return;
    }
    const auto title = command_feedback::village_label(*merchant, bundle_.protocol == 772);
    c.window = Window{c.next_window, 0, p.dimension, {}, 19, {}, 3};
    c.window->merchant = id;
    c.next_window = c.next_window % 100 + 1;
    out.send(p.id, wire_.open_screen(c.window->id, 19, title));
}
void Sessions::open_cart(const Player& p, EntityId id, const runtime::Engine& engine, net::Outbox& out) {
    const auto body = cart_image(engine, {p.dimension, id});
    if (!body || !cart_in_range(p, *body)) return;
    if (mount_window(*body)) {
        const auto number = view_.network_id(p.id, {p.dimension, id});
        if (!number) return;
        auto& c = clients_.at(p.id);
        if (c.window) close_window(p, out, true);
        const auto cargo = body->mob().equipped().profile.inventory.size();
        c.window = Window{c.next_window, 0, p.dimension, {}, horse_window, {}, static_cast<std::uint8_t>(2 + cargo)};
        c.window->cart = id;
        c.next_window = c.next_window % 100 + 1;
        out.send(p.id, wire_.horse_screen(c.window->id, *number, static_cast<unsigned>(cargo / 3)));
        return;
    }
    const auto& load = body->vehicle_load();
    if (!gameplay::CartData::capacity(load.type()) || load->loot) return;
    const bool hopper = load.type() == gameplay::CartType::hopper;
    const std::string_view kind = body->kind == gameplay::EntityKind::boat
        ? gameplay::boat_name(body->boat()).substr(10) : (hopper ? "hopper_minecart" : "chest_minecart");
    const protocol::Uuid uuid{body->uuid.high, body->uuid.low};
    const bool modern = bundle_.protocol == 772;
    auto title = command_feedback::entity_name(uuid, kind, modern);
    if (!load->name.empty()) {
        protocol::Reader reader(load->name.added().front().value);
        const auto name = protocol::nbt::read_network(reader);
        if (name && !reader.remaining()) title = command_feedback::entity_label(uuid, kind, modern, *name);
    }
    auto& c = clients_.at(p.id);
    if (c.window) close_window(p, out, true);
    c.window = Window{c.next_window, 0, p.dimension, {}, hopper ? 16 : 2, {},
                      static_cast<std::uint8_t>(load->slots.size())};
    c.window->cart = id;
    c.next_window = c.next_window % 100 + 1;
    out.send(p.id, wire_.open_screen(c.window->id, c.window->menu, title));
}

void Sessions::open_window(const Player& p, BlockPos at, const runtime::Engine& engine, net::Outbox& out) {
    const auto level = p.dimension;
    const auto state = engine.block(level, at);
    if (!state || !in_range(p, at)) return;
    auto positions = parts(engine, level, *state, at);
    const auto spec = menu(*state, positions.size() == 2);
    if (!spec) return;
    auto& c = clients_.at(p.id);
    if (c.window) close_window(p, out, true);
    auto title = protocol::nbt::Tag::compound();
    title.set("translate", protocol::nbt::Tag::string(std::string(spec->title)));
    for (const auto pos : positions) {
        const auto entity = engine.block_entity(level, pos);
        if (!entity || !*entity) continue;
        const auto added = (*entity)->components.added();
        const auto name = std::ranges::find(added, wire_.components().type_id("custom_name"), &ComponentPatch::Added::type);
        // A larger name is not worth decoding for every opening.
        if (name == added.end() || name->value.size() > observed_components) continue;
        protocol::Reader reader(name->value);
        const auto tag = protocol::nbt::read_network(reader);
        if (tag && !reader.remaining()) {
            title = *tag;
            break;
        }
    }
    c.window = Window{c.next_window, 0, level, at, spec->type, std::move(positions), spec->slots};
    c.next_window = c.next_window % 100 + 1;
    out.send(p.id, wire_.open_screen(c.window->id, spec->type, title));
}

void Sessions::close_window(const Player& p, net::Outbox& out, bool notify) {
    auto& c = clients_.at(p.id);
    const auto [position, velocity] = throw_from(p);
    Action action{p.id};
    action.closing = c.window && !notify && avatars() && config_.chunk_projection == ChunkProjection::current
                         ? Action::Closing::empty_cursor : Action::Closing::track_returns;
    if (c.window) {
        if (notify) out.send(p.id, wire_.close_screen(c.window->id));
        // A world transfer closes the old container in the rules. Never
        // submit a second close at the same coordinates in the new world.
        if (c.window->dimension == p.dimension) {
            if (c.window->merchant.value) {
                PlayerMerchant close{p.key(), c.window->merchant, PlayerMerchant::Action::close};
                close.sneaking = p.sneaking;
                admit(close, std::move(action));
            } else {
                admit(CloseContainer{p.key(), position, velocity, false, c.window->location(), c.window->cart}, std::move(action));
            }
        }
        c.window.reset();
        c.highlights.erase(c.highlights.lower_bound(player_slots), c.highlights.end());
        c.grid_resends = 0;
    } else admit(CloseContainer{p.key(), position, velocity, false}, std::move(action));
}

// Returning inputs or results fills empty or partial stacks. A recipe
// additionally takes plain ingredients. Neither can consume a full,
// enchanted tool that is already in storage.
void Sessions::Client::Hands::returned(bool recipe) {
    for (std::size_t i = 0; i < slots.size(); ++i) {
        auto& s = slots[i];
        if (!s) continue;
        if (i < 9 || s->empty() || s->count < gameplay::items::max_stack(*s) ||
            (recipe && i != offhand_slot && s->components.empty())) s.reset();
    }
}

void Sessions::Client::Hands::click(const input::ContainerClick& c, bool creative, bool bundles) {
    // Only project operations with a fixed mapping and a known outcome.
    // An external menu can change before the click is applied.
    const auto uncertain = [&] {
        slots.fill(std::nullopt);
        cursor.reset();
    };
    if (c.window) {
        dragging.reset();
        return uncertain();
    }
    const auto button = static_cast<std::uint8_t>(c.button);
    if (c.mode == 5) {
        const auto stage = button & 3;
        if (stage == 0) {
            const auto type = (button >> 2) & 3;
            if (type > (creative ? 2 : 1) || dragging == true || (cursor && cursor->empty())) dragging = false;
            else if (dragging && cursor) dragging = true;
            else dragging.reset();
        } else if (stage != 1) {
            if (stage == 2 && dragging != false) uncertain();
            dragging = false;
        }
        return;
    }
    // The first non-drag click cancels a drag and does nothing else.
    const auto prior = dragging;
    dragging = false;
    if (!prior) return uncertain();
    if (*prior) return;
    if (c.mode == 3) {
        if (creative) cursor.reset();
        return;
    }
    if (c.slot < 0) {
        if (c.mode == 0 && button == 0) cursor = ItemStack{};
        else if (c.mode == 0 && button == 1 && cursor && !cursor->empty()) {
            if (--cursor->count == 0) cursor = ItemStack{};
        }
        return;
    }
    if (c.mode == 6) {
        // Collecting onto a nonempty cursor cannot take unstackable tools.
        if (cursor && (cursor->empty() || cursor->count >= gameplay::items::max_stack(*cursor))) return;
        for (auto& s : slots)
            if (s && gameplay::items::max_stack(*s) > 1 && (!cursor || cursor->same_kind(*s))) s.reset();
        cursor.reset();
        return;
    }
    if (c.mode == 1) {
        if (button <= 1) {
            returned(false);
            slots[c.slot].reset();
        }
        return;
    }
    if (c.slot == 0) {
        returned(false);
        if (c.mode == 0) cursor.reset();
        return;
    }
    auto& slot = slots[c.slot];
    const bool ordinary = c.slot < 5 || c.slot >= 9;
    const auto fits = [](const ItemStack& s) {
        return s.empty() || s.count <= std::min<int>(max_stack_size, gameplay::items::max_stack(s));
    };
    if (c.mode == 2 && (button < 9 || button == 40)) {
        const auto index = button == 40 ? offhand_slot : hotbar_first + button;
        if (index == c.slot) return;
        auto& key = slots[index];
        if (ordinary && key && fits(*key)) std::swap(slot, key);
        else {
            // A restricted or oversized stack can require a split and return.
            returned(false);
            slot.reset();
            key.reset();
        }
    } else if (c.mode == 0 && button <= 1) {
        if (bundles && cursor && slot &&
            ((gameplay::bundles::enabled(*cursor) && (button == 0) != slot->empty()) ||
             (gameplay::bundles::enabled(*slot) && (button == 0) != cursor->empty()))) {
            // The authoritative edit depends on nested stack limits and
            // menu permissions. Do not project it as a normal hand swap.
            cursor.reset();
            slot.reset();
            return;
        }
        if (ordinary && cursor && slot && fits(*cursor)) {
            const bool split = button == 1 && ((cursor->empty() && slot->count > 1) ||
                                              (slot->empty() && cursor->count > 1));
            if (!split && (cursor->empty() || slot->empty() || !cursor->same_kind(*slot))) {
                std::swap(cursor, slot);
                return;
            }
        }
        cursor.reset();
        slot.reset();
    } else if (c.mode == 4 && (!cursor || cursor->empty())) slot.reset();
}

bool Sessions::menu_action(const Player& p, const server::Intent& intent, bool pending, net::Outbox& out) {
    auto& c = clients_.at(p.id);
    if (c.window && c.window->dimension != p.dimension) close_window(p, out, true);
    auto& w = c.window;
    const auto id = w ? w->id : 0;
    const bool spectator = p.profile.game_mode == 3;
    if (const auto* trade = std::get_if<input::SelectTrade>(&intent)) {
        if (!w || !w->merchant.value) return true;
        if (spectator || pending || trade->index < 0 || trade->index >= int(max_merchant_offers)) w->resync = true;
        else admit(PlayerMerchant{p.key(), w->merchant, PlayerMerchant::Action::select,
                                   static_cast<std::uint8_t>(trade->index)}, {p.id});
        return true;
    }
    if (const auto* select = std::get_if<input::BundleSelection>(&intent)) {
        if (!spectator && !pending && bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current)
            select_bundle(c, *select);
        return true;
    }
    if (const auto* click = std::get_if<input::ContainerClick>(&intent)) {
        if (click->window != id) return true;
        const int size = w ? w->size() : player_slots;
        if (spectator || pending || click->mode < 0 || click->mode > 6 ||
            (click->slot != -999 && (click->slot < 0 || click->slot >= size))) {
            if (w) w->resync = true;
            else c.resync = true;
            return true;
        }
        // The prediction is kept until the click has run, which can be long
        // after it arrived while the world is frozen.
        const auto retained = [](const std::optional<server::WireStack>& stack) {
            return stack ? stack->components.value_bytes() + stack->components.removed().size_bytes() : 0;
        };
        std::size_t bytes = retained(click->carried);
        for (const auto& [_, stack] : click->changed) bytes += retained(stack);
        if (!reserve_payload(bytes)) {
            if (w) w->resync = true;
            else c.resync = true;
            return true;
        }
        const auto [position, velocity] = throw_from(p);
        Action action{p.id};
        action.click = *click;
        if (w && w->merchant.value) {
            PlayerMerchant order{p.key(), w->merchant, PlayerMerchant::Action::click, 0,
                static_cast<std::uint8_t>(click->button), static_cast<std::uint8_t>(click->mode), click->slot};
            if (order.mode == 4 || (!order.mode && order.slot == -999)) order.sneaking = p.sneaking;
            if (order.valid() && order.slot != 2) order.bundle_index = bundle_click(c, *click);
            if (order.valid()) admit(order, std::move(action));
            else w->resync = true;
            return true;
        }
        admit(ContainerClick{p.key(), w ? w->location() : std::nullopt, click->slot, static_cast<std::uint8_t>(click->button),
                             static_cast<std::uint8_t>(click->mode), p.profile.game_mode == 1, position, velocity,
                             bundle_click(c, *click), w ? w->cart : EntityId{}}, std::move(action));
    } else if (const auto* close = std::get_if<input::ContainerClose>(&intent)) {
        // Returning the cursor and inputs needs no reach check, including
        // when the player closes their own grid during a move.
        if (close->window == id) close_window(p, out, false);
    } else if (const auto* change = std::get_if<input::SlotState>(&intent)) {
        if (w && !w->cart.value && !w->merchant.value && w->id == change->window && !spectator && change->slot >= 0 && change->slot < 9)
            admit(SetSlotEnabled{p.key(), w->pos, static_cast<std::uint8_t>(change->slot), change->enabled}, {p.id});
    } else if (const auto* button = std::get_if<input::ContainerButton>(&intent)) {
        if (w && !w->cart.value && !w->merchant.value && w->id == button->window && !spectator)
            admit(ContainerButton{p.key(), w->pos, button->button, p.profile.game_mode == 1}, {p.id});
    } else if (const auto* beacon = std::get_if<input::SetBeacon>(&intent)) {
        // The command queue takes known effects only.
        const auto known = [](const std::optional<std::int32_t>& effect) {
            return !effect || (*effect >= 0 && *effect <= max_beacon_effect);
        };
        if (w && w->menu == 9 && !spectator && known(beacon->primary) && known(beacon->secondary))
            admit(SetBeacon{p.key(), w->pos, beacon->primary, beacon->secondary}, {p.id});
    } else if (const auto* name = std::get_if<input::RenameItem>(&intent)) {
        if (w && w->menu == 8 && !spectator) {
            std::string cleaned;
            std::size_t units = 0;
            for (std::size_t i = 0; i < name->name.size(); ++i) {
                const auto ch = static_cast<unsigned char>(name->name[i]);
                if (ch < 32 || ch == 127) continue;
                if (ch == 0xc2 && i + 1 < name->name.size() && name->name[i + 1] == '\xa7') {
                    ++i;
                    continue;
                }
                if ((ch & 0xc0) != 0x80) units += ch >= 0xf0 ? 2 : 1;
                cleaned.push_back(name->name[i]);
            }
            if (units <= max_item_name) admit(RenameItem{p.key(), cleaned, p.profile.game_mode == 1}, {p.id});
        }
    } else if (const auto* book = std::get_if<input::EditBook>(&intent)) {
        const auto slot = book->hand == 40 ? offhand_slot :
                          book->hand >= 0 && book->hand < 9 ? hotbar_first + book->hand : 0;
        std::size_t bytes = book->title ? book->title->size() : 0;
        for (const auto& page : book->pages) bytes += page.size();
        if (!spectator && slot && reserve_payload(bytes))
            admit(EditBook{p.key(), static_cast<std::uint8_t>(slot), book->pages, book->title, p.profile.name}, {p.id});
    } else return false;
    return true;
}

void Sessions::sync_window(const Player& p, Client& c, const gameplay::PlayerInventory& inv,
                           const runtime::Engine& engine, net::Outbox& out) {
    auto& w = *c.window;
    const auto level = p.dimension;
    // A full queue leaves the window open until its close can be admitted.
    const auto close = [&] { if (commands_.can_admit(1)) close_window(p, out, true); };
    if (w.dimension != level) return close();
    std::optional<gameplay::BlockState> block;
    if (!w.cart.value && !w.merchant.value) {
        if (const auto here = engine.block(level, w.pos)) block = *here;
    }
    const auto spec = block ? menu(*block, w.parts.size() == 2) : std::nullopt;
    if (!w.cart.value && !w.merchant.value && (!spec || spec->type != w.menu || parts(engine, level, *block, w.pos) != w.parts ||
                          !in_range(p, w.pos))) return close();

    std::vector<server::WireStack> slots;
    slots.reserve(w.size());
    const auto add = [&](const auto& items) { for (const auto& item : items) slots.push_back(stack(item)); };
    std::vector<std::int32_t> data;
    const bool spectated = p.profile.game_mode == 3; // shows no choice (menus/workshops)
    switch (w.menu) {
    case 12: add(inv.table); break;
    case 24: add(inv.cutter); data = {spectated ? 0 : inv.cutter_recipe}; break;
    case 21:
        add(inv.smith);
        // The arrow is crossed out when three inputs make nothing.
        data = {std::ranges::none_of(std::span(inv.smith).first(3), &ItemStack::empty) && inv.smith[3].empty()};
        break;
    case 15: add(inv.grind); break;
    case 18: add(inv.loom); data = {spectated ? 0 : inv.loom_pattern}; break;
    case 8: add(inv.anvil); data = {inv.anvil_cost}; break;
    case 13:
        add(inv.enchant);
        data.assign(inv.enchant_costs.begin(), inv.enchant_costs.end());
        data.push_back(gameplay::experience::enchantment_seed(inv, bundle_));
        data.insert(data.end(), inv.enchant_clues.begin(), inv.enchant_clues.end());
        data.insert(data.end(), inv.enchant_clue_levels.begin(), inv.enchant_clue_levels.end());
        break;
    case 23: add(inv.cartography); break;
    case 9: add(inv.beacon); break;
    default: break;
    }
    std::optional<gameplay::Entity> seller;
    if (w.merchant.value) {
        const auto& session = inv.merchant.read();
        seller = cart_image(engine, {level, w.merchant});
        if (session.target != w.merchant || !seller || !seller->merchant_actor() ||
            !inv.avatar || inv.avatar->living.dead || p.profile.game_mode == 3 || seller->mob().health <= 0.f ||
            seller->resident().age < 0 || seller->resident().sleeping || w.menu != 19 ||
            std::hypot(seller->position.x - inv.avatar->position.x, seller->position.y - inv.avatar->position.y,
                       seller->position.z - inv.avatar->position.z) > 8.)
            return close();
        add(session.payment);
        const auto& resident = seller->resident();
        const auto show = gameplay::merchant::exchange(resident, session);
        slots.push_back(show ? stack(resident.profile.offers[show->recipe].sell) : server::WireStack{});
    } else if (w.cart.value) {
        const auto body = cart_image(engine, {level, w.cart});
        if (!body || !cart_in_range(p, *body) || !w.parts.empty()) return close();
        if (w.menu == horse_window) {
            if (!mount_window(*body)) return close();
            const auto& profile = body->mob().equipped().profile;
            slots.push_back(stack(profile.at(GearSlot::saddle)));
            slots.push_back(stack(profile.at(GearSlot::body)));
            add(profile.inventory);
        } else {
            if (mount_window(*body) || gameplay::CartData::capacity(body->vehicle_load().type()) != w.leading)
                return close();
            add(body->vehicle_load()->slots);
        }
    } else if (block->is(BlockType::ender_chest)) add(inv.ender);
    ItemStack result{};
    for (auto part : w.parts) {
        const auto entity = engine.block_entity(level, part);
        if (!entity || !*entity) continue;
        const auto& be = **entity;
        if (gameplay::is_container(block->type())) add(be.slots);
        switch (block->type()) {
        case BlockType::beacon: data = {be.levels, be.primary, be.secondary}; break;
        case BlockType::furnace: data = {be.lit_time, be.lit_total, be.cook_time, be.cook_total}; break;
        case BlockType::brewing_stand: data = {be.cook_time, be.lit_time}; break;
        case BlockType::lectern:
            if (be.slots.empty() || be.slots.front().empty()) {
                // Taking a book first clears the slot and resets the page.
                // Close on the next update, once the client saw the empty slot.
                if (!avatars() || w.remote.empty() || !w.remote.front() || !w.remote.front()->count)
                    return close();
                slots.emplace_back();
                data = {0};
                break;
            }
            slots.push_back(stack(be.slots.front()));
            data = {be.cook_time};
            break;
        case BlockType::crafter: {
            std::array<ItemStack, 9> grid{};
            for (int k = 0; k < 9; ++k) {
                data.push_back((be.disabled >> k) & 1);
                if (be.slots.size() == 9 && !data.back()) grid[k] = be.slots[k];
            }
            data.push_back(block->flag());
            if (config_.data && config_.data->game)
                result = gameplay::crafted(*config_.data->game, {3, 3, grid}, [&](int map) { return engine.map(map); },
                                           bundle_.rules->id == portal_rules);
            break;
        }
        default: break;
        }
    }
    if (slots.size() != w.leading) return close();
    if (w.menu != 17)
        for (int i = 9; i < offhand_slot; ++i) slots.push_back(stack(inv.slots[i]));
    if (w.menu == 7) slots.push_back(stack(result));
    const auto carried = stack(inv.cursor);
    const auto next = [&] { return w.state = (w.state + 1) & 32767; };
    if (w.resync || w.remote.size() != slots.size()) {
        const auto later = send_contents(p.id, c, w.id, next(), slots, carried, out);
        w.remote.assign(slots.begin(), slots.end());
        w.carried = carried;
        for (const auto i : later) {
            if (i < w.remote.size()) w.remote[i].reset();
            else w.carried.reset();
        }
        w.data.fill({}); // the properties follow the contents again
        w.resync = false;
    } else {
        const auto update = [&](std::size_t i) {
            if (send_slot(p.id, c, w.id, next(), static_cast<int>(i), slots[i], out)) w.remote[i] = slots[i];
            else w.remote[i].reset();
        };
        for (std::size_t i = 0; i < c.grid_resends; ++i) update(0);
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (w.remote[i] != slots[i]) update(i);
        if (w.carried != carried && send_slot(p.id, c, 0, 0, player_slots, carried, out)) w.carried = carried;
    }
    if (seller && !w.sent_offers)
        w.sent_offers = send_offers(p.id, c, w.id, seller->resident().profile, inv.merchant.read().standing,
                                    inv.merchant.read().hero, seller->kind == gameplay::EntityKind::villager, out);
    for (std::size_t k = 0; k < data.size(); ++k) {
        if (w.data[k] == data[k]) continue;
        w.data[k] = data[k];
        const auto value = w.menu == 8 ? std::clamp(data[k], -32768, 32767) : data[k];
        out.send(p.id, wire_.container_data(w.id, static_cast<std::int16_t>(k), static_cast<std::int16_t>(value)));
    }
}

} // namespace circuit::view
