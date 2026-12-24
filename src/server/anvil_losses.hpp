// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <map>
#include <optional>
#include <string>
#include <vector>

// How the importer names the things it could not keep, for the player who
// looks for them afterwards.
namespace circuit::server::anvil {

// The words of a saved text component (JSON in 1.21.4, a tag later) without
// its styles and actions.
[[nodiscard]] std::string plain_text(const protocol::nbt::Tag& component);
// The custom name of an actor or item and the owner of a pet or projectile:
// "Rex", owner 01234567-89ab-cdef-0123-456789abcdef. Empty without either.
[[nodiscard]] std::string subject(const protocol::nbt::Tag& record);
// The position of an actor as "x y z", for a place in the world.
[[nodiscard]] std::string standing(const protocol::nbt::Tag& actor);

// The losses of one import. All are counted. Each kind keeps its first places,
// and the list as a whole a bounded number of further ones.
class LossList {
public:
    static constexpr std::size_t first_places = 3;
    explicit LossList(std::size_t more) : more_(more) {}
    void add(ImportLoss loss);
    // Kinds with their counts and first places, for a refusal.
    [[nodiscard]] std::string summary() const;
    // In reading order, then one entry without a place for the rest of a kind.
    [[nodiscard]] std::vector<ImportLoss> take();

private:
    struct Kind {
        std::size_t count{}, places{};
        std::size_t unlisted{}, unlisted_places{};
        std::vector<std::size_t> first; // indexes into kept_
    };
    std::size_t more_;
    std::map<std::string, Kind> kinds_;
    std::vector<ImportLoss> kept_;
    std::optional<ImportLoss> last_;
    bool last_kept_{};
};

} // namespace circuit::server::anvil
