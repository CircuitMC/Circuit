// SPDX-License-Identifier: AGPL-3.0-only
#include "server_icon.hpp"
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace circuit::server {
namespace {
constexpr std::size_t side = 64;

std::uint32_t word(std::span<const std::byte> bytes) {
    std::uint32_t n{};
    for (auto b : bytes.first(4)) n = n << 8 | std::to_integer<std::uint32_t>(b);
    return n;
}

std::string base64(std::span<const std::byte> bytes) {
    constexpr std::string_view digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    text.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        std::uint32_t group{};
        for (std::size_t k = 0; k < 3; ++k) group = group << 8 | (i + k < bytes.size() ? std::to_integer<std::uint32_t>(bytes[i + k]) : 0);
        for (std::size_t k = 0; k < 4; ++k) text += i + k <= bytes.size() ? digits[group >> (18 - 6 * k) & 63] : '=';
    }
    return text;
}

void chunk(std::vector<std::byte>& out, std::string_view name, std::span<const std::byte> body) {
    const auto number = [&](std::uint32_t n) { for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::byte>(n >> shift)); };
    number(static_cast<std::uint32_t>(body.size()));
    const auto begin = out.size();
    for (char c : name) out.push_back(static_cast<std::byte>(c));
    out.insert(out.end(), body.begin(), body.end());
    number(static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const unsigned char*>(out.data() + begin), static_cast<uInt>(out.size() - begin))));
}
} // namespace

std::string icon_uri(std::span<const std::byte> png) { return "data:image/png;base64," + base64(png); }

std::expected<std::vector<std::byte>, std::string> read_icon(std::span<const std::byte> png) {
    using Error = std::unexpected<std::string>;
    constexpr std::array<unsigned char, 8> signature{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    const auto same = [](std::byte a, unsigned char b) { return std::to_integer<unsigned char>(a) == b; };
    if (png.size() < 33 || !std::ranges::equal(png.first(8), signature, same)) return Error("not a PNG file");
    if (word(png.subspan(16)) != side || word(png.subspan(20)) != side) return Error("must be 64 by 64 pixels");
    // Bits of a pixel, from the depth and the kinds of color.
    const auto depth = std::to_integer<std::size_t>(png[24]), color = std::to_integer<std::size_t>(png[25]);
    const std::size_t samples = color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 1;
    if (!depth || depth > 16 || color > 6) return Error("unknown kind of pixels");
    std::vector<std::byte> packed;
    std::size_t head = 0; // what comes before the pixels, with the palette
    for (std::size_t at = 8; at + 8 <= png.size();) {
        const auto size = word(png.subspan(at));
        const auto body = png.subspan(at + 8, std::min<std::size_t>(size, png.size() - at - 8));
        constexpr std::string_view name = "IDAT";
        if (std::ranges::equal(png.subspan(at + 4, 4), name, same)) {
            if (!head) head = at;
            packed.insert(packed.end(), body.begin(), body.end());
        }
        if (png.size() - at - 8 < std::size_t{size} + 4) break;
        at += std::size_t{size} + 12;
    }
    // Interlaced rows take a little more room, never less.
    const std::size_t least = side * (1 + (side * depth * samples + 7) / 8);
    std::vector<unsigned char> rows(2 * least);
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) return Error("cannot be read");
    stream.next_in = reinterpret_cast<unsigned char*>(packed.data());
    stream.avail_in = static_cast<uInt>(packed.size());
    stream.next_out = rows.data();
    stream.avail_out = static_cast<uInt>(rows.size());
    const bool ended = inflate(&stream, Z_FINISH) == Z_STREAM_END;
    const std::size_t size = rows.size() - stream.avail_out;
    inflateEnd(&stream);
    if (size < least) return Error("its pixels are incomplete");
    if (!ended) {
        auto room = compressBound(static_cast<uLong>(size));
        packed.resize(room);
        if (compress(reinterpret_cast<unsigned char*>(packed.data()), &room, rows.data(), static_cast<uLong>(size)) != Z_OK)
            return Error("cannot be read");
        packed.resize(room);
    }
    std::vector<std::byte> picture(png.begin(), png.begin() + static_cast<std::ptrdiff_t>(head));
    chunk(picture, "IDAT", packed);
    chunk(picture, "IEND", {});
    return picture;
}
} // namespace circuit::server
