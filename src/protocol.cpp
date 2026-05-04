#include "protocol.h"

#include <arpa/inet.h>
#include <cstring>

namespace rudp {

std::vector<uint8_t> Packet::serialize() const {
    std::vector<uint8_t> buffer(PacketHeader::WIRE_SIZE + payload.size());

    // Serialize header in network byte order
    uint32_t net_seq = htonl(header.seq_num);
    uint32_t net_ack = htonl(header.ack_num);
    uint16_t net_len = htons(header.payload_len);

    size_t offset = 0;
    std::memcpy(buffer.data() + offset, &net_seq, 4); offset += 4;
    std::memcpy(buffer.data() + offset, &net_ack, 4); offset += 4;
    buffer[offset] = header.flags; offset += 1;
    std::memcpy(buffer.data() + offset, &net_len, 2); offset += 2;

    // Copy payload
    if (!payload.empty()) {
        std::memcpy(buffer.data() + offset, payload.data(), payload.size());
    }

    return buffer;
}

bool Packet::deserialize(const uint8_t* data, size_t len, Packet& out) {
    if (len < PacketHeader::WIRE_SIZE) {
        return false;
    }

    // Parse header from network byte order
    size_t offset = 0;
    uint32_t net_seq, net_ack;
    uint16_t net_len;

    std::memcpy(&net_seq, data + offset, 4); offset += 4;
    std::memcpy(&net_ack, data + offset, 4); offset += 4;
    out.header.flags = data[offset]; offset += 1;
    std::memcpy(&net_len, data + offset, 2); offset += 2;

    out.header.seq_num = ntohl(net_seq);
    out.header.ack_num = ntohl(net_ack);
    out.header.payload_len = ntohs(net_len);

    // Validate payload length
    size_t expected_payload = len - PacketHeader::WIRE_SIZE;
    if (out.header.payload_len > expected_payload) {
        return false;  // Truncated packet
    }

    // Extract payload
    if (out.header.payload_len > 0) {
        out.payload.assign(data + offset, data + offset + out.header.payload_len);
    } else {
        out.payload.clear();
    }

    return true;
}

Packet Packet::make_ack(uint32_t ack_num) {
    Packet pkt;
    pkt.header.seq_num = 0;
    pkt.header.ack_num = ack_num;
    pkt.header.flags = static_cast<uint8_t>(PacketFlags::ACK);
    pkt.header.payload_len = 0;
    return pkt;
}

Packet Packet::make_syn(uint32_t seq_num) {
    Packet pkt;
    pkt.header.seq_num = seq_num;
    pkt.header.ack_num = 0;
    pkt.header.flags = static_cast<uint8_t>(PacketFlags::SYN);
    pkt.header.payload_len = 0;
    return pkt;
}

Packet Packet::make_syn_ack(uint32_t seq_num, uint32_t ack_num) {
    Packet pkt;
    pkt.header.seq_num = seq_num;
    pkt.header.ack_num = ack_num;
    pkt.header.flags = static_cast<uint8_t>(PacketFlags::SYN | PacketFlags::ACK);
    pkt.header.payload_len = 0;
    return pkt;
}

Packet Packet::make_fin(uint32_t seq_num) {
    Packet pkt;
    pkt.header.seq_num = seq_num;
    pkt.header.ack_num = 0;
    pkt.header.flags = static_cast<uint8_t>(PacketFlags::FIN);
    pkt.header.payload_len = 0;
    return pkt;
}

Packet Packet::make_data(uint32_t seq_num, const uint8_t* data, size_t len) {
    Packet pkt;
    pkt.header.seq_num = seq_num;
    pkt.header.ack_num = 0;
    pkt.header.flags = static_cast<uint8_t>(PacketFlags::DATA);
    pkt.header.payload_len = static_cast<uint16_t>(len);
    pkt.payload.assign(data, data + len);
    return pkt;
}

} // namespace rudp
