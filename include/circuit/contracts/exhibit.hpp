// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/stored_placement.hpp>
#include <array>
#include <bit>
#include <utility>
#include <string_view>

namespace circuit::contracts {

enum class ExhibitType : std::uint8_t { interaction, marker, item, block, text };
inline constexpr std::string_view exhibit_types[]{
    "minecraft:interaction","minecraft:marker","minecraft:item_display","minecraft:block_display","minecraft:text_display"
};
inline constexpr std::string_view billboards[]{"fixed","vertical","horizontal","center"};
inline constexpr std::string_view displays[]{"none","thirdperson_lefthand","thirdperson_righthand","firstperson_lefthand",
    "firstperson_righthand","head","gui","ground","fixed"};
inline constexpr std::string_view alignments[]{"center","left","right"};

[[nodiscard]] constexpr std::optional<ExhibitType> exhibit_type(std::string_view name) noexcept {
    for (unsigned i = 0; i < std::size(exhibit_types); ++i)
        if (exhibit_types[i] == name || exhibit_types[i].substr(10) == name) return ExhibitType(i);
    return {};
}

struct ExhibitContact {
    PlayerKey player{};
    std::int64_t timestamp{};
    bool operator==(const ExhibitContact&) const = default;
    [[nodiscard]] bool valid() const noexcept { return player != PlayerKey{} || !timestamp; }
};

struct DisplayTransform {
    std::array<float,3> translation{}, scale{1,1,1};
    std::array<float,4> left{0,0,0,1}, right{0,0,0,1};
    std::int32_t start{}, duration{}, teleport{}, glow{-1};
    float range{1}, shadow{}, strength{1};
    std::uint8_t billboard{}, sky{16}, light{16};
    bool operator==(const DisplayTransform&) const = default;
    [[nodiscard]] bool valid() const noexcept {
        const auto finite = [](float f) { return std::isfinite(f); };
        return std::ranges::all_of(translation,finite) && std::ranges::all_of(scale,finite) &&
               std::ranges::all_of(left,finite) && std::ranges::all_of(right,finite) &&
               teleport >= 0 && teleport <= 59 && finite(range) && finite(shadow) && finite(strength) &&
               billboard < std::size(billboards) && ((sky == 16 && light == 16) || (sky < 16 && light < 16));
    }
};

struct Caption {
    std::int32_t length{200}, background{0x40000000};
    std::uint8_t opacity{255}, flags{};
    bool operator==(const Caption&) const = default;
    [[nodiscard]] bool valid() const noexcept { return flags < 24; }
};

// A marker's attachment is a nameless compound. A text display keeps its
// release's native component (a JSON string in 769, a component in 772).
struct Exhibit {
    static constexpr std::size_t limit = StorageValue::max_bytes + 256;
    DisplayTransform transform{};
    Caption caption{};
    StorageLiteral attachment{};
    ExhibitContact attack{}, use{};
    ItemStack item{};
    std::uint32_t state{};
    float yaw{}, pitch{}, width{}, height{};
    std::uint8_t model{}, flags{};
    std::uint16_t text_protocol{};
    enum Flag : std::uint8_t { silent = 1, no_gravity = 2, glowing = 4, invulnerable = 8, response = 16, grounded = 32 };
    bool operator==(const Exhibit&) const = default;

    [[nodiscard]] bool valid(ExhibitType type) const noexcept {
        if (std::to_underlying(type) >= std::size(exhibit_types) || !std::isfinite(yaw) || !std::isfinite(pitch) ||
            !std::isfinite(width) || !std::isfinite(height) || flags > 63 || !attack.valid() || !use.valid()) return false;
        if (type != ExhibitType::interaction && ((flags & response) || attack != ExhibitContact{} || use != ExhibitContact{}))
            return false;
        if ((type == ExhibitType::marker && (width || height)) ||
            (type == ExhibitType::interaction && (width < 0 || height < 0))) return false;
        if (type < ExhibitType::item ? transform != DisplayTransform{} : !transform.valid()) return false;
        if (type != ExhibitType::block && state) return false;
        if (type == ExhibitType::item) {
            if (model >= std::size(displays) || (item.empty() ? item != ItemStack{} : item.count > 99)) return false;
        } else if (model || item != ItemStack{}) return false;
        const auto raw = attachment.bytes();
        if (raw.size() > StorageValue::max_bytes) return false;
        if (type == ExhibitType::text) {
            if (!caption.valid()) return false;
            if (raw.empty()) return text_protocol == 0;
            const auto kind = std::to_integer<int>(raw.front());
            return text_protocol == 769 ? kind == 8 : text_protocol == 772 && (kind == 8 || kind == 9 || kind == 10);
        }
        if (caption != Caption{} || text_protocol) return false;
        return raw.empty() || (type == ExhibitType::marker && raw.front() == std::byte{10});
    }

    void digest(auto& h) const {
        fields(*this,[&](auto v) {
            if constexpr (std::is_same_v<decltype(v),float>) h.add(std::bit_cast<std::uint32_t>(v));
            else h.add(v);
            return true;
        });
        h.add(attachment.bytes().size());
        for (auto b : attachment.bytes()) h.add(std::to_integer<std::uint8_t>(b));
        h.add(item.item); h.add(item.count); h.add(item.damage);
        h.add(item.components.hash());
    }

    // Both the replay and the checkpoint delimit this record. Store the
    // stack with the enclosing codec so its component validation is shared.
    [[nodiscard]] std::vector<std::byte> encode() const {
        std::vector<std::byte> out;
        out.reserve(184+attachment.bytes().size());
        fields(*this,[&](auto v) {
            auto bytes = std::bit_cast<std::array<std::byte,sizeof(v)>>(v);
            if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(bytes);
            out.insert(out.end(),bytes.begin(),bytes.end());
            return true;
        });
        const auto tail = attachment.bytes();
        out.insert(out.end(),tail.begin(),tail.end());
        return out;
    }
    [[nodiscard]] static std::optional<Exhibit> decode(std::span<const std::byte> raw) {
        Exhibit e;
        if (raw.size() > limit || !fields(e,[&]<typename T>(T& value) {
            if (raw.size() < sizeof(T)) return false;
            std::array<std::byte,sizeof(T)> bytes;
            std::copy_n(raw.begin(),sizeof(T),bytes.begin());
            if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(bytes);
            value = std::bit_cast<T>(bytes);
            raw = raw.subspan(sizeof(T));
            return true;
        })) return {};
        if (!raw.empty()) {
            auto tag = StorageLiteral::read(raw);
            if (!tag) return {};
            e.attachment = std::move(*tag);
        }
        return e;
    }
private:
    static bool fields(auto& e, auto visit) {
        auto& v = e.transform;
        auto& c = e.caption;
        for (auto* a : {&v.translation,&v.scale}) for (auto& n : *a) if (!visit(n)) return false;
        for (auto* a : {&v.left,&v.right}) for (auto& n : *a) if (!visit(n)) return false;
        for (auto* action : {&e.attack,&e.use})
            if (!visit(action->player.hi) || !visit(action->player.lo) || !visit(action->timestamp)) return false;
        return visit(v.start) && visit(v.duration) && visit(v.teleport) && visit(v.glow) &&
               visit(v.range) && visit(v.shadow) && visit(v.strength) && visit(v.billboard) &&
               visit(v.sky) && visit(v.light) && visit(c.length) && visit(c.background) && visit(c.opacity) &&
               visit(c.flags) && visit(e.state) && visit(e.yaw) && visit(e.pitch) && visit(e.width) &&
               visit(e.height) && visit(e.model) && visit(e.flags) && visit(e.text_protocol);
    }
};

struct ExhibitSummon {
    Exhibit object{};
    std::vector<std::string> tags{};
    bool operator==(const ExhibitSummon&) const = default;
};

} // namespace circuit::contracts
