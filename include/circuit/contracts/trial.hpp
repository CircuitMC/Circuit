// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/time.hpp>
#include <circuit/entity/uuid.hpp>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace circuit::contracts::trial {

// A named configuration stays a reference to the selected data pack.
// A configured egg or an inline command can instead store the choices.
struct Spawn {
    std::string id;
    std::optional<Vec3> position{};
    std::string equipment;
    float drop_chance{};
    std::optional<std::int32_t> size{};
    bool baby{}, no_ai{}, no_gravity{}, persistent{}, silent{};
    bool operator==(const Spawn&) const = default;
};

template <class T> struct Entry {
    T data;
    std::uint32_t weight{1};
    bool operator==(const Entry&) const = default;
};

struct Config {
    std::int32_t range{4}, interval{40};
    float total{6}, simultaneous{2}, total_per_player{2}, simultaneous_per_player{1};
    std::vector<Entry<Spawn>> potentials{};
    std::vector<Entry<std::string>> rewards{{"minecraft:spawners/trial_chamber/consumables"},
                                            {"minecraft:spawners/trial_chamber/key"}};
    std::string hazards{"minecraft:spawners/trial_chamber/items_to_drop_when_ominous"};
    bool operator==(const Config&) const = default;
};
using Profile = std::variant<Config, std::string>;

struct Spawner {
    Profile normal{}, ominous{};
    std::int32_t radius{14}, cooldown{36000};
    std::vector<PlayerKey> players{};
    std::vector<entity::Uuid> mobs{};
    std::int32_t spawned{};
    Tick next{}, ends{};
    std::optional<Spawn> selected{};
    std::string reward;
    // Runtime selection of the projectile or item sequence. Only the
    // persistent fields above have corresponding Anvil tags.
    Tick next_item{};
    std::vector<Entry<ItemStack>> items{};
    bool operator==(const Spawner&) const = default;
};

struct Vault {
    std::string loot{"minecraft:chests/trial_chambers/reward"}, preview;
    double activation{4}, deactivation{4.5};
    ItemStack key{}; // an explicit config with no key disables unlocking
    std::vector<PlayerKey> rewarded{}, connected{};
    std::vector<ItemStack> pending{};
    std::int32_t total{};
    Tick resumes{};
    double particle_range{4.5};
    ItemStack display{};
    // The sound rate limit survives native recovery.
    std::optional<Tick> last_failure{};
    bool operator==(const Vault&) const = default;
};

inline constexpr std::size_t max_players = 128, max_choices = 256;
inline constexpr std::size_t max_payload = 2u << 20;

class Record {
    using Data = std::variant<Spawner, Vault>;
    std::shared_ptr<const Data> data_{};
public:
    Record() = default;
    explicit Record(Spawner value) : data_(std::make_shared<const Data>(std::move(value))) {}
    explicit Record(Vault value) : data_(std::make_shared<const Data>(std::move(value))) {}
    explicit operator bool() const noexcept { return bool(data_); }
    [[nodiscard]] const Spawner* spawner() const noexcept { return std::get_if<Spawner>(data_.get()); }
    [[nodiscard]] const Vault* vault() const noexcept { return std::get_if<Vault>(data_.get()); }
    [[nodiscard]] bool valid(std::int32_t protocol = 0) const noexcept;
    bool operator==(const Record& other) const {
        return data_ == other.data_ || (data_ && other.data_ && *data_ == *other.data_);
    }
};

[[nodiscard]] bool valid(const Config&) noexcept;
[[nodiscard]] bool valid(const Spawn&) noexcept;
[[nodiscard]] std::vector<std::byte> encode(const Record&);
[[nodiscard]] std::optional<Record> decode(std::span<const std::byte>, bool vault);

} // namespace circuit::contracts::trial
