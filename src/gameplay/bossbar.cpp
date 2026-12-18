// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/bossbar.hpp>
#include <algorithm>
#include <array>
#include <numeric>

namespace circuit::gameplay {

namespace {
using Buckets = std::array<std::uint8_t, BossBars::max_bars>;
static_assert(BossBars::max_bars == 128);

std::uint8_t bucket(std::string_view id, unsigned bits) noexcept {
    // Resource identifiers are ASCII. Fold the namespace and the path
    // separately, using unsigned 32-bit arithmetic for wraparound.
    const auto fold = [](std::string_view text) {
        std::uint32_t value{};
        for (unsigned char c : text) value = 31u * value + c;
        return value;
    };
    const auto split = id.find(':');
    const auto hash = 31u * fold(id.substr(0, split)) + fold(id.substr(split + 1));
    return static_cast<std::uint8_t>((hash ^ (hash >> 16)) & ((1u << bits) - 1));
}

bool canonical_keys(BossOrder::Keys keys) noexcept {
    if (keys.size() > BossBars::max_bars) return false;
    std::string_view previous;
    for (const auto key : keys) {
        if (key <= previous || !contracts::valid_boss_id(key)) return false;
        previous = key;
    }
    return true;
}

std::uint8_t bits_for(std::size_t count, std::uint8_t bits = 4) noexcept {
    while (4 * count > 3u * (1u << bits)) ++bits;
    return bits;
}

// The caller checks the input bound before gathering any references.
using KeyBuffer = std::array<std::string_view, BossBars::max_bars>;
BossOrder::Keys keys_of(const auto& entries, KeyBuffer& buffer) noexcept {
    std::size_t size{};
    for (const auto& [id, bar] : entries) buffer[size++] = id;
    return {buffer.data(), size};
}

// A valid permutation already groups the buckets. Only a larger table or
// a break in lexical order inside a bucket needs extra history.
bool needs_order(const BossOrder& order, BossOrder::Keys keys) noexcept {
    if (order.bucket_bits != bits_for(keys.size())) return true;
    for (std::size_t i = 1; i < order.ranks.size(); ++i) {
        const auto a = order.ranks[i - 1], b = order.ranks[i];
        if (a > b && bucket(keys[a], order.bucket_bits) == bucket(keys[b], order.bucket_bits)) return true;
    }
    return false;
}

void group(BossOrder& order, const Buckets& buckets) {
    std::stable_sort(order.ranks.begin(), order.ranks.end(),
                     [&](auto a, auto b) { return buckets[a] < buckets[b]; });
}
} // namespace

bool BossOrder::valid(Keys keys) const noexcept {
    if (bucket_bits < 4 || bucket_bits > 8 || ranks.size() != keys.size() ||
        !canonical_keys(keys) || bits_for(keys.size(), bucket_bits) != bucket_bits) return false;
    std::array<bool, BossBars::max_bars> seen{};
    std::uint8_t previous{};
    for (const auto rank : ranks) {
        if (rank >= keys.size() || seen[rank]) return false;
        const auto at = bucket(keys[rank], bucket_bits);
        if (at < previous) return false;
        previous = at;
        seen[rank] = true;
    }
    return true;
}

std::optional<BossOrder> BossOrder::canonical(Keys keys) {
    if (!canonical_keys(keys)) return {};
    BossOrder result;
    result.bucket_bits = bits_for(keys.size());
    result.ranks.resize(keys.size());
    std::iota(result.ranks.begin(), result.ranks.end(), 0);
    Buckets buckets{};
    for (auto rank : result.ranks) buckets[rank] = bucket(keys[rank], result.bucket_bits);
    group(result, buckets);
    return result;
}

std::optional<BossOrder> BossOrder::inserted(Keys keys, std::string_view id) const {
    if (keys.size() >= BossBars::max_bars || !contracts::valid_boss_id(id) || !valid(keys)) return {};
    const auto pos = std::ranges::lower_bound(keys, id);
    if (pos != keys.end() && *pos == id) return {};
    const auto rank = static_cast<std::uint8_t>(pos - keys.begin());
    BossOrder result;
    result.bucket_bits = bits_for(keys.size() + 1, bucket_bits);
    result.ranks.reserve(keys.size() + 1);
    Buckets buckets{};
    for (auto old : ranks) {
        const auto index = static_cast<std::uint8_t>(old + (old >= rank));
        result.ranks.push_back(index);
        buckets[index] = bucket(keys[old], result.bucket_bits);
    }
    buckets[rank] = bucket(id, result.bucket_bits);
    if (result.bucket_bits == bucket_bits) {
        const auto after = std::ranges::upper_bound(result.ranks, buckets[rank], {}, [&](auto i) { return buckets[i]; });
        result.ranks.insert(after, rank);
    } else {
        result.ranks.push_back(rank);
        group(result, buckets);
    }
    return result;
}

std::optional<BossOrder> BossOrder::removed(Keys keys, std::string_view id) const {
    if (!valid(keys)) return {};
    const auto pos = std::ranges::lower_bound(keys, id);
    if (pos == keys.end() || *pos != id) return {};
    const auto rank = static_cast<std::uint8_t>(pos - keys.begin());
    BossOrder result;
    result.bucket_bits = bucket_bits;
    result.ranks.reserve(keys.size() - 1);
    for (auto old : ranks)
        if (old != rank) result.ranks.push_back(static_cast<std::uint8_t>(old - (old > rank)));
    return result;
}

bool BossBar::valid() const noexcept {
    return name.valid() && value >= 0 && maximum > 0 && color <= contracts::BossColor::white &&
           overlay <= contracts::BossOverlay::notched_20 && contracts::valid_boss_players(players);
}

const BossBar* BossBars::find(std::string_view id) const {
    const auto it = entries_.find(id);
    return it == entries_.end() ? nullptr : &it->second;
}

BossResult BossBars::apply(const contracts::BossMutation& command) {
    using Write = contracts::BossMutation;
    if (!command.valid()) return std::unexpected(BossError::invalid_command);
    const auto it = entries_.find(command.id);
    if (const auto* create = std::get_if<Write::Create>(&command.write)) {
        if (it != entries_.end()) return std::unexpected(BossError::duplicate);
        if (entries_.size() >= max_bars) return std::unexpected(BossError::capacity);
        KeyBuffer keys;
        auto next = order_.inserted(keys_of(entries_, keys), command.id);
        if (!next) return std::unexpected(BossError::invalid_image);
        entries_.emplace(command.id, BossBar{create->name});
        order_ = std::move(*next);
        return {};
    }
    if (it == entries_.end()) return std::unexpected(BossError::missing);
    auto& bar = it->second;
    if (std::holds_alternative<Write::Remove>(command.write)) {
        KeyBuffer keys;
        auto next = order_.removed(keys_of(entries_, keys), command.id);
        if (!next) return std::unexpected(BossError::invalid_image);
        memberships_ -= bar.players.size();
        entries_.erase(it);
        order_ = std::move(*next);
        return {};
    }
    if (const auto* members = std::get_if<Write::Players>(&command.write)) {
        const auto rest = memberships_ - bar.players.size();
        if (members->members.size() > max_memberships - rest) return std::unexpected(BossError::capacity);
        if (bar.players == members->members) return std::unexpected(BossError::unchanged);
        bar.players = members->members;
        memberships_ = rest + bar.players.size();
        return {};
    }
    const auto set = []<class T>(T& field, const T& value) -> BossResult {
        if (field == value) return std::unexpected(BossError::unchanged);
        // Build a full replacement before touching a multi-field title.
        field = T(value);
        return {};
    };
    if (const auto* name = std::get_if<Write::Rename>(&command.write)) return set(bar.name, name->name);
    if (const auto* value = std::get_if<Write::Value>(&command.write)) return set(bar.value, value->amount);
    if (const auto* max = std::get_if<Write::Maximum>(&command.write)) return set(bar.maximum, max->amount);
    if (const auto* color = std::get_if<Write::Color>(&command.write)) return set(bar.color, color->color);
    if (const auto* style = std::get_if<Write::Overlay>(&command.write)) return set(bar.overlay, style->overlay);
    return set(bar.visible, std::get<Write::Visible>(command.write).visible);
}

bool BossBars::Image::valid_order() const noexcept {
    if (!order) return true;
    if (entries.size() > max_bars) return false;
    KeyBuffer keys;
    const auto ids = keys_of(entries, keys);
    return order->valid(ids) && needs_order(*order, ids);
}

BossBars::Image BossBars::image() const {
    Image result;
    result.entries.assign(entries_.begin(), entries_.end());
    KeyBuffer keys;
    if (needs_order(order_, keys_of(entries_, keys))) result.order = order_;
    return result;
}

BossResult BossBars::restore(const Image& image) {
    if (image.entries.size() > max_bars) return std::unexpected(BossError::capacity);
    std::string_view previous;
    std::size_t count{};
    for (const auto& [id, bar] : image.entries) {
        if (!contracts::valid_boss_id(id) || id <= previous || !bar.valid()) return std::unexpected(BossError::invalid_image);
        if (bar.players.size() > max_memberships - count) return std::unexpected(BossError::capacity);
        count += bar.players.size();
        previous = id;
    }
    if (!image.valid_order()) return std::unexpected(BossError::invalid_image);
    KeyBuffer keys;
    auto order = image.order ? image.order : BossOrder::canonical(keys_of(image.entries, keys));
    if (!order) return std::unexpected(BossError::invalid_image);
    decltype(entries_) replacement(image.entries.begin(), image.entries.end());
    entries_.swap(replacement);
    order_ = std::move(*order);
    memberships_ = count;
    return {};
}

} // namespace circuit::gameplay
