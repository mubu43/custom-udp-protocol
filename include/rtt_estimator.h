#pragma once

#include "common.h"
#include <cstdint>

namespace rudp {

/// RTT Estimator using TCP-style Smoothed RTT (SRTT) calculation.
///
/// Implements RFC 6298:
///   SRTT = (1 - alpha) * SRTT + alpha * RTT_sample
///   RTTVAR = (1 - beta) * RTTVAR + beta * |SRTT - RTT_sample|
///   RTO = SRTT + 4 * RTTVAR
///
/// Where alpha = 1/8, beta = 1/4 (implemented with integer shifts).
class RttEstimator {
public:
    RttEstimator();

    /// Update the estimator with a new RTT sample (in microseconds).
    /// @param rtt_us Measured round-trip time in microseconds
    void add_sample(uint32_t rtt_us);

    /// Get the current Retransmission Timeout (RTO) in microseconds.
    uint32_t rto_us() const { return rto_us_; }

    /// Get the current Smoothed RTT in microseconds.
    uint32_t srtt_us() const { return srtt_us_; }

    /// Get the current RTT variance in microseconds.
    uint32_t rttvar_us() const { return rttvar_us_; }

    /// Called when a retransmission timeout occurs.
    /// Doubles the RTO (exponential backoff).
    void on_timeout();

    /// Reset the estimator to initial state.
    void reset();

private:
    uint32_t srtt_us_;      // Smoothed RTT
    uint32_t rttvar_us_;    // RTT variance
    uint32_t rto_us_;       // Retransmission timeout
    bool has_sample_;       // Whether we've received at least one sample
};

} // namespace rudp
