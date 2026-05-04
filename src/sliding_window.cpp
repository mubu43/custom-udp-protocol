#include "sliding_window.h"

namespace rudp {

SlidingWindow::SlidingWindow(uint32_t window_size)
    : window_size_(window_size)
    , base_seq_(0)
    , next_seq_(0)
    , last_ack_(0)
    , dup_ack_count_(0)
{
}

bool SlidingWindow::packet_sent(const Packet& pkt) {
    uint32_t seq = pkt.header.seq_num;

    // Check if within window
    if (in_flight() >= window_size_) {
        return false;
    }

    unacked_[seq] = pkt;
    unacked_[seq].send_time = Clock::now();

    // Advance next_seq if this is the expected next
    if (seq == next_seq_) {
        next_seq_ = seq + 1;
    } else if (seq >= next_seq_) {
        next_seq_ = seq + 1;
    }

    return true;
}

std::vector<Packet> SlidingWindow::process_ack(uint32_t ack_num) {
    std::vector<Packet> acknowledged;

    if (ack_num <= base_seq_) {
        // Duplicate ACK or old ACK
        return acknowledged;
    }

    // Remove all packets with seq < ack_num (cumulative ACK)
    auto it = unacked_.begin();
    while (it != unacked_.end() && it->first < ack_num) {
        acknowledged.push_back(std::move(it->second));
        it = unacked_.erase(it);
    }

    // Advance base
    base_seq_ = ack_num;
    dup_ack_count_ = 0;

    return acknowledged;
}

std::optional<Packet> SlidingWindow::get_packet(uint32_t seq_num) const {
    auto it = unacked_.find(seq_num);
    if (it != unacked_.end()) {
        return it->second;
    }
    return std::nullopt;
}

void SlidingWindow::mark_retransmitted(uint32_t seq_num, TimePoint now) {
    auto it = unacked_.find(seq_num);
    if (it != unacked_.end()) {
        it->second.send_time = now;
        it->second.retransmit_count++;
    }
}

void SlidingWindow::set_window_size(uint32_t size) {
    if (size < 1) size = 1;
    if (size > MAX_WINDOW_SIZE) size = MAX_WINDOW_SIZE;
    window_size_ = size;
}

uint32_t SlidingWindow::record_duplicate_ack(uint32_t ack_num) {
    if (ack_num == last_ack_) {
        dup_ack_count_++;
    } else {
        last_ack_ = ack_num;
        dup_ack_count_ = 1;
    }
    return dup_ack_count_;
}

} // namespace rudp
