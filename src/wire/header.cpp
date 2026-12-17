#include "wire/header.hpp"

namespace p2p::wire {

void write_header(BufferWriter& out, const PacketHeader& header) noexcept {
    out.write_u16(kMagic);
    out.write_u8(header.type);
    out.write_u8(header.flags);
    out.write_u16(header.seq);
    out.write_u16(header.ack);
    out.write_u32(header.ack_bits);
    out.write_u32(header.salt);
    out.write_u16(header.ack_delay);
}

std::expected<PacketHeader, HeaderError> read_header(BufferReader& in) noexcept {
    if (in.remaining() < kHeaderSize) {
        return std::unexpected(HeaderError::TooShort);
    }
    if (in.read_u16() != kMagic) {
        return std::unexpected(HeaderError::BadMagic);
    }
    PacketHeader header;
    header.type = in.read_u8();
    header.flags = in.read_u8();
    header.seq = in.read_u16();
    header.ack = in.read_u16();
    header.ack_bits = in.read_u32();
    header.salt = in.read_u32();
    header.ack_delay = in.read_u16();
    return header;
}

}  // namespace p2p::wire
