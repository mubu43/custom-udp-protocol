#pragma once

#include "common.h"
#include <cstdint>

namespace rudp {

/// Congestion control state
enum class CongestionState {
    SLOW_START,         // Exponential growth until ssthresh
    CONGESTION_AVOIDANCE,  // Linear growth (additive increase)
    FAST_RECOVERY,      // After fast retransmit
};

/// Simplified TCP-like Congestion Control.
///
/// Implements:
///   - Slow Start: cwnd doubles each RTT (exponential growth)
///   - Congestion Avoidance: cwnd += 1/cwnd each ACK (linear growth)
///   - Fast Retransmit: On 3 duplicate ACKs, halve cwnd
///   - Timeout: Reset cwnd to 1, ssthresh = cwnd/2
///
/// The effective window is: min(cwnd, receiver_window)
class CongestionControl {
public:
    CongestionControl();

    /// Called when an ACK is received (successful delivery).
    /// Increases the congestion window based on current state.
    void on_ack_received();

    /// Called when 3 duplicate ACKs are detected (packet loss signal).
    /// Triggers fast retransmit: ssthresh = cwnd/2, cwnd = ssthresh + 3.
    void on_duplicate_acks();

    /// Called when a retransmission timeout occurs (severe congestion).
    /// ssthresh = cwnd/2, cwnd = 1 (back to slow start).
    void on_timeout();

    /// Get the current effective window size (in packets).
    uint32_t effective_window() const { return cwnd_; }

    /// Get the current congestion state.
    CongestionState state() const { return state_; }

    /// Get current slow-start threshold.
    uint32_t ssthresh() const { return ssthresh_; }

private:
    void transition_to(CongestionState new_state);

    uint32_t cwnd_;             // Congestion window (packets)
    uint32_t ssthresh_;         // Slow-start threshold
    CongestionState state_;
    uint32_t acks_in_avoidance_; // Counter for additive increase
};

} // namespace rudp
