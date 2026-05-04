#pragma once

#include "common.h"
#include "protocol.h"
#include "sliding_window.h"
#include "rtt_estimator.h"
#include "timer_wheel.h"
#include "congestion_control.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace rudp {

/// Connection state machine states
enum class ConnectionState {
    CLOSED,
    SYN_SENT,       // Sender: sent SYN, waiting for SYN-ACK
    SYN_RECEIVED,   // Receiver: got SYN, sent SYN-ACK
    ESTABLISHED,    // Data transfer active
    FIN_SENT,       // Sent FIN, waiting for ACK
    FIN_RECEIVED,   // Received FIN, sent ACK
    TERMINATED,     // Connection fully closed
};

/// Statistics for the connection
struct ConnectionStats {
    uint64_t packets_sent{0};
    uint64_t packets_received{0};
    uint64_t bytes_sent{0};
    uint64_t bytes_received{0};
    uint64_t retransmissions{0};
    uint64_t acks_sent{0};
    uint64_t duplicate_acks{0};
    uint64_t timeouts{0};
    uint32_t current_rtt_us{0};
    uint32_t current_rto_us{0};
    uint32_t current_cwnd{0};
};

/// Callback types
using SendCallback = std::function<void(const uint8_t* data, size_t len)>;
using DataCallback = std::function<void(const uint8_t* data, size_t len)>;

/// RUDPConnection manages the full state machine for a reliable UDP connection.
///
/// It coordinates:
///   - The sliding window (tracking in-flight packets)
///   - The RTT estimator (adaptive timeouts)
///   - The timer wheel (efficient retransmission scheduling)
///   - Congestion control (flow management)
///
/// Usage:
///   1. Create connection with send callback (how to put bytes on wire)
///   2. Call connect() (sender) or listen() (receiver)
///   3. Call send_data() to queue reliable delivery
///   4. Call on_packet_received() when raw bytes arrive from the socket
///   5. Call tick() periodically to advance timers
class RUDPConnection {
public:
    /// Create a connection.
    /// @param send_fn Callback to transmit raw bytes over UDP
    /// @param data_fn Callback when reliable data is delivered to application
    RUDPConnection(SendCallback send_fn, DataCallback data_fn);
    ~RUDPConnection();

    // Non-copyable
    RUDPConnection(const RUDPConnection&) = delete;
    RUDPConnection& operator=(const RUDPConnection&) = delete;

    /// Initiate connection (sender side). Sends SYN.
    void connect();

    /// Wait for incoming connection (receiver side).
    void listen();

    /// Send data reliably. May be queued if window is full.
    /// @param data Pointer to data to send
    /// @param len Length of data
    /// @return Number of bytes accepted (may be less than len if queue full)
    size_t send_data(const uint8_t* data, size_t len);

    /// Process a received raw packet from the network.
    /// @param data Raw packet bytes (header + payload)
    /// @param len Length of received data
    void on_packet_received(const uint8_t* data, size_t len);

    /// Advance internal timers. Must be called at regular intervals.
    /// @param now Current time
    void tick(TimePoint now);

    /// Initiate graceful shutdown (sends FIN).
    void close();

    /// Get current connection state.
    ConnectionState state() const { return state_; }

    /// Get connection statistics.
    ConnectionStats stats() const;

    /// Check if connection is in a state that can send data.
    bool is_established() const { return state_ == ConnectionState::ESTABLISHED; }

    /// Check if connection is fully closed.
    bool is_closed() const {
        return state_ == ConnectionState::CLOSED || state_ == ConnectionState::TERMINATED;
    }

    /// Get the next expected sequence number (receiver side).
    uint32_t expected_seq() const { return expected_seq_; }

private:
    void transmit_packet(Packet& pkt);
    void schedule_retransmit(uint32_t seq_num);
    void handle_retransmit(uint32_t seq_num);
    void send_ack();
    void handle_syn(const Packet& pkt);
    void handle_syn_ack(const Packet& pkt);
    void handle_data(const Packet& pkt);
    void handle_ack(const Packet& pkt);
    void handle_fin(const Packet& pkt);

    // Connection state
    ConnectionState state_{ConnectionState::CLOSED};
    uint32_t local_seq_{0};         // Our starting sequence
    uint32_t expected_seq_{0};      // Next seq we expect from peer

    // Core components
    SlidingWindow send_window_;
    RttEstimator rtt_estimator_;
    TimerWheel timer_wheel_;
    CongestionControl congestion_;

    // Callbacks
    SendCallback send_fn_;
    DataCallback data_fn_;

    // Statistics
    ConnectionStats stats_;

    // Send queue for data that couldn't fit in the window
    std::vector<uint8_t> send_queue_;

    // Mutex for thread safety (if tick() runs on different thread)
    mutable std::mutex mutex_;
};

} // namespace rudp
