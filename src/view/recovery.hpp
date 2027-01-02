// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/net/link.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <exception>
#include <set>
#include <utility>
#include <vector>

// A server keeps running when the records of a turn do not fit what the
// presentation expects. Only such a mismatch is recovered. A failed read of
// the world is not one, whatever its type.
namespace circuit::view::recovery {

// Not a std::exception, so that no handler of a mismatch takes it.
struct EngineFailure {
    std::exception_ptr cause;
};

// True for the errors the presentation raises about the records it was given,
// including an absent entry it looked up and a value no packet can carry.
[[nodiscard]] bool mismatch(const std::exception& e) noexcept;

// The client data of a block. A block whose data cannot be encoded is shown
// with an empty compound when the tolerance allows that.
template <class Make> auto tile_data(const server::Tolerance& tolerance, std::string_view part, Make make) -> decltype(make()) {
    try {
        return make();
    } catch (const std::exception& e) {
        if (!tolerance || !tolerance(e, part)) throw;
        return protocol::nbt::Tag::compound();
    }
}

// Forwards every read and marks what the engine throws.
class Reads : public runtime::Engine {
    template <class F> static decltype(auto) read(F f) {
        try {
            return f();
        } catch (...) {
            throw EngineFailure{std::current_exception()};
        }
    }

public:
    explicit Reads(const runtime::Engine& engine) : e_(engine) {}

    bool entity_occupied(entity::Uuid id) const override { return read([&] { return e_.entity_occupied(id); }); }
    void advance(const std::vector<contracts::Command>&) override;
    contracts::Tick time() const override { return read([&] { return e_.time(); }); }
    const runtime::FaultUnit* fault_unit() const noexcept override { return e_.fault_unit(); }
    const std::vector<contracts::TraceRecord>& trace() const override { return read([&]() -> auto& { return e_.trace(); }); }
    gameplay::WorldDump dump() const override { return read([&] { return e_.dump(); }); }
    std::optional<DragonBar> dragon_bar() const override { return read([&] { return e_.dragon_bar(); }); }
    const gameplay::RaidState* raids() const override { return read([&] { return e_.raids(); }); }
    runtime::Globals globals() const override { return read([&] { return e_.globals(); }); }
    gameplay::ScoreSnapshot score_snapshot() const override { return read([&] { return e_.score_snapshot(); }); }
    std::span<const runtime::ScoreUpdate> score_updates() const override { return read([&] { return e_.score_updates(); }); }
    const runtime::BlockEffects& block_effects() const override { return read([&]() -> auto& { return e_.block_effects(); }); }
    std::span<const runtime::ScoreRelease> score_releases() const override { return read([&] { return e_.score_releases(); }); }
    gameplay::BossSnapshot boss_snapshot() const override { return read([&] { return e_.boss_snapshot(); }); }
    std::span<const runtime::BossUpdate> boss_updates() const override { return read([&] { return e_.boss_updates(); }); }
    contracts::editor::TemplateLibrary structure_templates() const override { return read([&] { return e_.structure_templates(); }); }
    gameplay::StorageSnapshot storage_snapshot() const override { return read([&] { return e_.storage_snapshot(); }); }
    std::span<const runtime::StorageUpdate> storage_updates() const override {
        return read([&] { return e_.storage_updates(); });
    }
    std::vector<std::string> sequence_names() const override { return read([&] { return e_.sequence_names(); }); }
    std::optional<gameplay::RandomSequence> random_sequence(const std::string& id,
                                                            const gameplay::SequenceIdHash& hash) const override {
        return read([&] { return e_.random_sequence(id, hash); });
    }
    std::vector<std::string> scheduled_functions() const override { return read([&] { return e_.scheduled_functions(); }); }
    std::span<const runtime::PlacementUpdate> placement_updates() const override {
        return read([&] { return e_.placement_updates(); });
    }
    const gameplay::MapData* map(std::int32_t id) const override { return read([&] { return e_.map(id); }); }
    const runtime::ChangeFeed& changes() const override { return read([&]() -> auto& { return e_.changes(); }); }
    const std::vector<contracts::TraceRecord>& events() const override { return read([&]() -> auto& { return e_.events(); }); }
    const runtime::PersistenceChanges& persistence() const override {
        return read([&]() -> auto& { return e_.persistence(); });
    }
    runtime::CloseWork close_work() const override { return read([&] { return e_.close_work(); }); }
    const std::vector<contracts::ChunkKey>& light_candidates() const override {
        return read([&]() -> auto& { return e_.light_candidates(); });
    }
    std::optional<gameplay::ColumnStructures> structure_index(contracts::ChunkKey key) const override {
        return read([&] { return e_.structure_index(key); });
    }
    const gameplay::StructureProgram* structure_program(contracts::DimensionId d) const override {
        return read([&] { return e_.structure_program(d); });
    }
    const gameplay::StructureOrigins& structure_origins(contracts::DimensionId d) const override {
        return read([&]() -> auto& { return e_.structure_origins(d); });
    }
    void find_place(contracts::DimensionId d, gameplay::places::Search& search) const override {
        read([&] { e_.find_place(d, search); return 0; });
    }
    std::optional<runtime::ColumnSnapshot> column(contracts::ChunkKey key) const override {
        return read([&] { return e_.column(key); });
    }
    std::optional<runtime::ColumnSnapshot> column_light(contracts::ChunkKey key) const override {
        return read([&] { return e_.column_light(key); });
    }
    std::optional<std::uint32_t> generation(contracts::ChunkKey key) const override {
        return read([&] { return e_.generation(key); });
    }
    std::optional<gameplay::Motion> piston_motion_at_start(contracts::DimensionId d, contracts::BlockPos p) const override {
        return read([&] { return e_.piston_motion_at_start(d, p); });
    }
    contracts::Result<gameplay::BlockState> block(contracts::DimensionId d, contracts::BlockPos p) const override {
        return read([&] { return e_.block(d, p); });
    }
    std::string_view biome_at(contracts::DimensionId d, contracts::BlockPos p) const override {
        return read([&] { return e_.biome_at(d, p); });
    }
    const gameplay::BiomeWeather* overworld_weather(std::string_view name) const override {
        return read([&] { return e_.overworld_weather(name); });
    }
    std::optional<std::int32_t> overworld_sea_level() const override { return read([&] { return e_.overworld_sea_level(); }); }
    contracts::Result<std::optional<gameplay::BlockEntity>> block_entity(contracts::DimensionId d,
                                                                         contracts::BlockPos p) const override {
        return read([&] { return e_.block_entity(d, p); });
    }
    std::optional<gameplay::PlayerInventory> player(contracts::PlayerKey key) const override {
        return read([&] { return e_.player(key); });
    }
    std::span<const gameplay::Criterion> criteria() const override { return read([&] { return e_.criteria(); }); }
    std::span<const gameplay::CartStep> cart_path(contracts::DimensionId d, contracts::EntityId id) const override {
        return read([&] { return e_.cart_path(d, id); });
    }
    const gameplay::food::Protection* death_protection(contracts::OrderKey key) const override {
        return read([&] { return e_.death_protection(key); });
    }
    const contracts::DispensedEquipment* dispensed_equipment(contracts::OrderKey key) const override {
        return read([&] { return e_.dispensed_equipment(key); });
    }
    const contracts::ItemStack* granted_item(contracts::OrderKey key) const override {
        return read([&] { return e_.granted_item(key); });
    }
    std::optional<gameplay::Entity> appearance(contracts::DimensionId d, contracts::EntityId id) const override {
        return read([&] { return e_.appearance(d, id); });
    }
    std::optional<gameplay::Entity> entity(contracts::DimensionId d, contracts::EntityId id) const override {
        return read([&] { return e_.entity(d, id); });
    }
    std::pair<std::uint8_t, std::uint8_t> light(contracts::DimensionId d, contracts::BlockPos p) const override {
        return read([&] { return e_.light(d, p); });
    }
    std::optional<std::vector<const gameplay::Entity*>> entities_near(
        contracts::DimensionId d, contracts::BlockPos center, std::uint8_t radius) const override {
        return read([&] { return e_.entities_near(d, center, radius); });
    }
    bool visit_loaded_entities(contracts::DimensionId d,
                               const std::function<void(const gameplay::Entity&)>& visit) const override {
        return read([&] { return e_.visit_loaded_entities(d, visit); });
    }

private:
    const runtime::Engine& e_;
};

// Knows which clients are inside a bundle, so that an abandoned one can be
// closed. A client holds back everything until the second delimiter.
class Bundles final : public net::Outbox {
public:
    Bundles(net::Outbox& out, net::Bytes delimiter) : out_(out), delimiter_(std::move(delimiter)) {}

    void send(net::ConnId to, std::span<const std::byte> packet) override {
        if (std::ranges::equal(packet, delimiter_)) toggle(to);
        out_.send(to, packet);
    }
    void send(net::ConnId to, const net::Frame& frames) override {
        if (frames && std::ranges::contains(shared_, frames)) toggle(to);
        out_.send(to, frames);
    }
    void send(std::span<const net::ConnId> to, const net::Frame& frames) override {
        if (frames && std::ranges::contains(shared_, frames)) for (auto id : to) toggle(id);
        out_.send(to, frames);
    }
    net::Frame share(std::span<const std::byte> packet) override {
        auto frame = out_.share(packet);
        if (std::ranges::equal(packet, delimiter_)) shared_.push_back(frame);
        return frame;
    }
    void kick(net::ConnId to, std::string_view reason) override { out_.kick(to, reason); }
    void flush() override { out_.flush(); }

    void close() {
        for (auto id : std::exchange(open_, {})) out_.send(id, delimiter_);
    }

private:
    void toggle(net::ConnId id) {
        if (!open_.insert(id).second) open_.erase(id);
    }
    net::Outbox& out_;
    net::Bytes delimiter_;
    std::vector<net::Frame> shared_;
    std::set<net::ConnId> open_;
};

} // namespace circuit::view::recovery
