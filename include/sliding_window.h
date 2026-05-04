#pragma once

#include "common.h"
#include "protocol.h"
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace rudp {

/// Sliding Window manages the sender's view of unacknowledged packets.
///
/// The window tracks:
///   - Which packets have been sent but not yet acknowledged
///   - The current window boundaries (base and next sequence numbers)
///   - Duplicate ACK counting for fast retransmit detection
///
/// Window state:
///   [0..base-1]       = acknowledged (done)
///   [base..next-1]    = sent, awaiting ACK (in flight)
///   [next..base+size] = available to send
///   [base+size..]     = cannot send yet (window full)
class SlidingWindow {
public:
    explicit SlidingWindow(uint32_t window_size = INITIAL_WINDOW_SIZE);

    /// Record that a packet has been sent.
    /// @param pkt The packet that was transmitted
    /// @return true if the packet was within the window
    bool packet_sent(const Packet& pkt);

    /// Process an incoming ACK.
    /// @param ack_num The cumulative acknowledgement number
    /// @return Packets that were acknowledged (removed from window)
    std::vector<Packet> process_ack(uint32_t ack_num);

    /// Get a packet for retransmission by sequence number.
    /// @return The packet if found in the unacked map
    std::optional<Packet> get_packet(uint32_t seq_num) const;

    /// Mark a packet as retransmitted (updates its send_time and count).
    void mark_retransmitted(uint32_t seq_num, TimePoint now);

    /// Check if the window has space for more packets.
    bool has_space() const { return in_flight() < window_size_; }

    /// Number of packets currently in flight (sent but unacked).
    uint32_t in_flight() const { return next_seq_ - base_seq_; }

    /// Get the next sequence number to use for sending.
    uint32_t next_seq() const { return next_seq_; }

    /// Get the base (oldest unacknowledged) sequence number.
    uint32_t base_seq() const { return base_seq_; }

    /// Set the window size (called by congestion control).
    void set_window_size(uint32_t size);

    /// Get current window size.
    uint32_t window_size() const { return window_size_; }

    /// Record a duplicate ACK and return duplicate count.
    uint32_t record_duplicate_ack(uint32_t ack_num);

    /// Check if the window is empty (all packets acknowledged).
    bool is_empty() const { return base_seq_ == next_seq_; }

    /// Get all unacknowledged packets (for iteration during timeouts).
    const std::map<uint32_t, Packet>& unacked_packets() const { return unacked_; }

private:
    uint32_t window_size_;
    uint32_t base_seq_;         // Oldest unacked sequence number
    uint32_t next_seq_;         // Next sequence to send
    uint32_t last_ack_;         // Last ACK number received
    uint32_t dup_ack_count_;    // Consecutive duplicate ACKs

    // Sent-but-unacknowledged packets, keyed by sequence number
    std::map<uint32_t, Packet> unacked_;
};

} // namespace rudp
