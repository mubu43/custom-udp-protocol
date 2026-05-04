#pragma once

#include "common.h"
#include <cstdint>
#include <cstring>
#include <array>
#include <vector>

namespace rudp {

/// Protocol flags (1 byte)
enum class PacketFlags : uint8_t {
    NONE    = 0x00,
    SYN     = 0x01,  // Connection initiation
    ACK     = 0x02,  // Acknowledgement
    FIN     = 0x04,  // Connection termination
    RST     = 0x08,  // Reset connection
    DATA    = 0x10,  // Contains payload data
    SACK    = 0x20,  // Selective acknowledgement
};

// Bitwise operators for flags
inline PacketFlags operator|(PacketFlags a, PacketFlags b) {
    return static_cast<PacketFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
inline PacketFlags operator&(PacketFlags a, PacketFlags b) {
    return static_cast<PacketFlags>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}
inline bool has_flag(PacketFlags flags, PacketFlags test) {
    return (static_cast<uint8_t>(flags) & static_cast<uint8_t>(test)) != 0;
}

/// RUDP Wire Protocol Header (11 bytes, packed)
/// Layout:
///   [SeqNum: 4 bytes][AckNum: 4 bytes][Flags: 1 byte][PayloadLen: 2 bytes]
struct __attribute__((packed)) PacketHeader {
    uint32_t seq_num;       // Sequence number of this packet
    uint32_t ack_num;       // Acknowledgement number (next expected seq)
    uint8_t  flags;         // PacketFlags bitmask
    uint16_t payload_len;   // Length of payload following header

    // Total header size on wire
    static constexpr size_t WIRE_SIZE = 11;
};

static_assert(sizeof(PacketHeader) == PacketHeader::WIRE_SIZE,
              "PacketHeader must be exactly 11 bytes on wire");

/// A complete RUDP packet (header + payload)
struct Packet {
    PacketHeader header{};
    std::vector<uint8_t> payload;

    // Metadata (not transmitted, used internally)
    TimePoint send_time{};          // When this packet was (last) sent
    uint32_t retransmit_count{0};   // Number of retransmissions

    Packet() = default;

    Packet(uint32_t seq, PacketFlags flags, const uint8_t* data, size_t len)
        : payload(data, data + len)
    {
        header.seq_num = seq;
        header.ack_num = 0;
        header.flags = static_cast<uint8_t>(flags);
        header.payload_len = static_cast<uint16_t>(len);
    }

    /// Serialize packet to wire format (network byte order)
    std::vector<uint8_t> serialize() const;

    /// Deserialize from wire bytes. Returns true on success.
    static bool deserialize(const uint8_t* data, size_t len, Packet& out);

    /// Create an ACK packet
    static Packet make_ack(uint32_t ack_num);

    /// Create a SYN packet
    static Packet make_syn(uint32_t seq_num);

    /// Create a SYN-ACK packet
    static Packet make_syn_ack(uint32_t seq_num, uint32_t ack_num);

    /// Create a FIN packet
    static Packet make_fin(uint32_t seq_num);

    /// Create a DATA packet
    static Packet make_data(uint32_t seq_num, const uint8_t* data, size_t len);
};

} // namespace rudp
