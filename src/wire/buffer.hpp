#pragma once

// Bounds-checked, big-endian (network order) serialization.
//
// Both classes use a *sticky error*: the first out-of-bounds write or read
// marks the buffer as failed, and every later call becomes a no-op (writes)
// or returns zero/empty (reads). Encoders and decoders therefore check ok()
// once at the end instead of after every field. Nothing is ever read or
// written outside the span.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace p2p::wire {

/// Strings are prefixed with a u8 length, so this is their maximum size.
inline constexpr std::size_t kMaxStringSize = 255;

class BufferWriter {
  public:
    explicit BufferWriter(std::span<std::byte> buffer) noexcept : buffer_{buffer} {}

    void write_u8(std::uint8_t value) noexcept;
    void write_u16(std::uint16_t value) noexcept;
    void write_u32(std::uint32_t value) noexcept;
    void write_i16(std::int16_t value) noexcept;
    void write_bytes(std::span<const std::byte> bytes) noexcept;

    /// u8 length prefix followed by the bytes. Fails if longer than 255.
    void write_string(std::string_view text) noexcept;

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return buffer_.size() - size_; }

    /// The bytes written so far.
    [[nodiscard]] std::span<const std::byte> written() const noexcept {
        return buffer_.first(size_);
    }

  private:
    /// Returns where to write `n` bytes, or an empty span (and fails) if
    /// there is no room.
    std::span<std::byte> claim(std::size_t n) noexcept;

    std::span<std::byte> buffer_;
    std::size_t size_ = 0;
    bool ok_ = true;
};

class BufferReader {
  public:
    explicit BufferReader(std::span<const std::byte> buffer) noexcept : buffer_{buffer} {}

    std::uint8_t read_u8() noexcept;
    std::uint16_t read_u16() noexcept;
    std::uint32_t read_u32() noexcept;
    std::int16_t read_i16() noexcept;

    /// A view into the underlying buffer (no copy).
    std::span<const std::byte> read_bytes(std::size_t n) noexcept;

    /// Everything not yet read (never fails).
    std::span<const std::byte> read_remaining() noexcept;

    /// u8 length prefix followed by the bytes.
    std::string read_string();

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] std::size_t position() const noexcept { return pos_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return buffer_.size() - pos_; }

    /// Succeeded and consumed every byte: the usual "decode finished" check.
    [[nodiscard]] bool done() const noexcept { return ok_ && remaining() == 0; }

  private:
    std::span<const std::byte> take(std::size_t n) noexcept;

    std::span<const std::byte> buffer_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

}  // namespace p2p::wire
