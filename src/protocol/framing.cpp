// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <circuit/protocol/framing.hpp>
#include <format>
#include <stdexcept>
#include <zlib.h>

namespace circuit::protocol {

std::expected<void, CodecError> FrameDecoder::feed(std::span<const std::byte> bytes) {
    if (read_ > 0 && read_ >= buffer_.size() / 2) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(read_));
        read_ = 0;
    }
    if (buffered() + bytes.size() > limits_.max_buffered) return std::unexpected(CodecError::too_large);
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    return {};
}

// The texts are those of tools/probe/topics/join/inputs.py.
std::expected<std::optional<Bytes>, CodecError> FrameDecoder::next() {
    for (;;) {
        Reader r(std::span<const std::byte>(buffer_).subspan(read_));
        const auto length = r.varint();
        // A fourth length byte is invalid even when already buffered and
        // redundant (the encoded value itself may still be small).
        if (r.position_in_input() > 3 || (!length && buffered() >= 3)) {
            fault_ = "io.netty.handler.codec.CorruptedFrameException: length wider than 21-bit";
            return std::unexpected(CodecError::too_large);
        }
        if (!length) return std::optional<Bytes>{};
        if (*length < 0) return std::unexpected(CodecError::malformed);
        if (static_cast<std::size_t>(*length) > limits_.max_frame) return std::unexpected(CodecError::too_large);
        if (r.remaining() < static_cast<std::size_t>(*length)) return std::optional<Bytes>{};
        const auto frame = *r.raw(static_cast<std::size_t>(*length));
        read_ += r.position_in_input();
        if (frame.empty()) continue;

        if (threshold_ < 0) return std::optional<Bytes>{Bytes(frame.begin(), frame.end())};
        Reader c(frame);
        const auto size = c.varint();
        if (!size) return std::unexpected(CodecError::malformed);
        if (*size == 0) {
            // Uncompressed packets must be shorter than the threshold.
            if (c.remaining() >= static_cast<std::size_t>(threshold_)) return std::unexpected(CodecError::malformed);
            const auto rest = c.rest();
            if (rest.empty()) continue;
            return std::optional<Bytes>{Bytes(rest.begin(), rest.end())};
        }
        constexpr std::string_view badly = "io.netty.handler.codec.DecoderException: Badly compressed packet - size of ";
        if (*size < threshold_) {
            fault_ = std::format("{}{} is below server threshold of {}", badly, *size, threshold_);
            return std::unexpected(CodecError::malformed);
        }
        if (static_cast<std::size_t>(*size) > limits_.max_uncompressed) {
            fault_ = std::format("{}{} is larger than protocol maximum of {}", badly, *size, limits_.max_uncompressed);
            return std::unexpected(CodecError::too_large);
        }
        auto data = inflate_exact(c.rest(), static_cast<std::size_t>(*size));
        if (!data) {
            fault_ = "io.netty.handler.codec.DecoderException: java.util.zip.DataFormatException: incorrect header check";
            return std::unexpected(data.error());
        }
        return std::optional<Bytes>{std::move(*data)};
    }
}

std::expected<Bytes, CodecError> try_encode_frame(std::span<const std::byte> packet, std::int32_t threshold) {
    if (packet.size() > FrameLimits{}.max_uncompressed) return std::unexpected(CodecError::too_large);
    Writer body;
    if (threshold < 0) {
        body.raw(packet);
    } else if (packet.size() >= static_cast<std::size_t>(threshold)) {
        body.varint(static_cast<std::int32_t>(packet.size()));
        body.raw(deflate_bytes(packet));
    } else {
        body.varint(0);
        body.raw(packet);
    }
    if (body.size() > FrameLimits{}.max_frame) return std::unexpected(CodecError::too_large);
    Writer out;
    out.varint(static_cast<std::int32_t>(body.size()));
    out.raw(body.bytes());
    return out.take();
}

Bytes encode_frame(std::span<const std::byte> packet, std::int32_t threshold) {
    auto frame = try_encode_frame(packet, threshold);
    if (!frame) throw std::length_error("protocol: frame exceeds the maximum size");
    return std::move(*frame);
}

Decoded<PacketView> open_packet(std::span<const std::byte> packet) {
    Reader r(packet);
    const auto id = r.varint();
    if (!id) return std::unexpected(CodecError::malformed);
    if (*id < 0) return std::unexpected(CodecError::malformed);
    return PacketView{*id, Reader(r.rest(), true)};
}

Bytes deflate_bytes(std::span<const std::byte> data, int level) {
    uLongf size = compressBound(static_cast<uLong>(data.size()));
    Bytes out(size);
    if (compress2(reinterpret_cast<Bytef*>(out.data()), &size, reinterpret_cast<const Bytef*>(data.data()),
                  static_cast<uLong>(data.size()), level)
        != Z_OK)
        throw std::runtime_error("protocol: compression failed");
    out.resize(size);
    return out;
}

Decoded<Bytes> inflate_exact(std::span<const std::byte> data, std::size_t size) {
    Bytes out(size);
    z_stream z{};
    if (inflateInit(&z) != Z_OK) throw std::runtime_error("protocol: inflate init failed");
    // zlib counts in 32 bits: feed input and output in bounded pieces.
    constexpr std::size_t piece = std::size_t{1} << 30;
    std::size_t in = 0, produced = 0;
    int rc = Z_OK;
    while (rc == Z_OK) {
        if (z.avail_in == 0 && in < data.size()) {
            const auto n = std::min(piece, data.size() - in);
            z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(data.data() + in));
            z.avail_in = static_cast<uInt>(n);
            in += n;
        }
        const auto room = std::min(piece, out.size() - produced);
        z.next_out = reinterpret_cast<Bytef*>(out.data() + produced);
        z.avail_out = static_cast<uInt>(room);
        rc = inflate(&z, in == data.size() ? Z_FINISH : Z_NO_FLUSH);
        produced += room - z.avail_out;
        // Without input left or room to fill, more calls make no progress.
        if (rc == Z_BUF_ERROR || (rc == Z_OK && produced == out.size() && z.avail_in == 0 && in == data.size())) break;
    }
    const bool all_input = z.avail_in == 0 && in == data.size();
    inflateEnd(&z);
    // The stream must end exactly at the declared size, using all its input.
    if (rc != Z_STREAM_END || produced != size || !all_input) return std::unexpected(CodecError::malformed);
    return out;
}

} // namespace circuit::protocol
