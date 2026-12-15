#include "wire/buffer.hpp"

#include <algorithm>
#include <bit>

namespace p2p::wire {

// ---------------------------------------------------------------------------
// BufferWriter
// ---------------------------------------------------------------------------

std::span<std::byte> BufferWriter::claim(std::size_t n) noexcept {
    if (!ok_ || n > remaining()) {
        ok_ = false;
        return {};
    }
    auto out = buffer_.subspan(size_, n);
    size_ += n;
    return out;
}

void BufferWriter::write_u8(std::uint8_t value) noexcept {
    if (auto out = claim(1); !out.empty()) {
        out[0] = std::byte{value};
    }
}

void BufferWriter::write_u16(std::uint16_t value) noexcept {
    if (auto out = claim(2); !out.empty()) {
        out[0] = std::byte(value >> 8U);
        out[1] = std::byte(value & 0xFFU);
    }
}

void BufferWriter::write_u32(std::uint32_t value) noexcept {
    if (auto out = claim(4); !out.empty()) {
        out[0] = std::byte((value >> 24U) & 0xFFU);
        out[1] = std::byte((value >> 16U) & 0xFFU);
        out[2] = std::byte((value >> 8U) & 0xFFU);
        out[3] = std::byte(value & 0xFFU);
    }
}

void BufferWriter::write_i16(std::int16_t value) noexcept {
    write_u16(std::bit_cast<std::uint16_t>(value));
}

void BufferWriter::write_bytes(std::span<const std::byte> bytes) noexcept {
    if (auto out = claim(bytes.size()); !out.empty()) {
        std::ranges::copy(bytes, out.begin());
    }
}

void BufferWriter::write_string(std::string_view text) noexcept {
    if (text.size() > kMaxStringSize) {
        ok_ = false;
        return;
    }
    // Check room for the whole string up front so a failed write never
    // leaves a dangling length prefix.
    if (!ok_ || 1 + text.size() > remaining()) {
        ok_ = false;
        return;
    }
    write_u8(static_cast<std::uint8_t>(text.size()));
    write_bytes(std::as_bytes(std::span{text.data(), text.size()}));
}

// ---------------------------------------------------------------------------
// BufferReader
// ---------------------------------------------------------------------------

std::span<const std::byte> BufferReader::take(std::size_t n) noexcept {
    if (!ok_ || n > remaining()) {
        ok_ = false;
        return {};
    }
    auto out = buffer_.subspan(pos_, n);
    pos_ += n;
    return out;
}

std::uint8_t BufferReader::read_u8() noexcept {
    const auto in = take(1);
    return in.empty() ? 0 : std::to_integer<std::uint8_t>(in[0]);
}

std::uint16_t BufferReader::read_u16() noexcept {
    const auto in = take(2);
    if (in.empty()) {
        return 0;
    }
    return static_cast<std::uint16_t>((std::to_integer<unsigned>(in[0]) << 8U) |
                                      std::to_integer<unsigned>(in[1]));
}

std::uint32_t BufferReader::read_u32() noexcept {
    const auto in = take(4);
    if (in.empty()) {
        return 0;
    }
    return (std::to_integer<std::uint32_t>(in[0]) << 24U) |
           (std::to_integer<std::uint32_t>(in[1]) << 16U) |
           (std::to_integer<std::uint32_t>(in[2]) << 8U) | std::to_integer<std::uint32_t>(in[3]);
}

std::int16_t BufferReader::read_i16() noexcept {
    return std::bit_cast<std::int16_t>(read_u16());
}

std::span<const std::byte> BufferReader::read_bytes(std::size_t n) noexcept {
    return take(n);
}

std::span<const std::byte> BufferReader::read_remaining() noexcept {
    if (!ok_) {
        return {};
    }
    return take(remaining());
}

std::string BufferReader::read_string() {
    const std::size_t length = read_u8();
    const auto in = take(length);
    if (!ok_) {
        return {};
    }
    std::string out(in.size(), '\0');
    std::ranges::transform(in, out.begin(),
                           [](std::byte b) { return std::to_integer<char>(b); });
    return out;
}

}  // namespace p2p::wire
