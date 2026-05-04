#include "congestion_control.h"

#include <algorithm>

namespace rudp {

CongestionControl::CongestionControl()
    : cwnd_(INITIAL_WINDOW_SIZE)
    , ssthresh_(MAX_WINDOW_SIZE / 2)
    , state_(CongestionState::SLOW_START)
    , acks_in_avoidance_(0)
{
}

void CongestionControl::on_ack_received() {
    switch (state_) {
    case CongestionState::SLOW_START:
        // Exponential growth: cwnd += 1 for each ACK
        // (effectively doubles cwnd each RTT)
        cwnd_++;
        if (cwnd_ >= ssthresh_) {
            transition_to(CongestionState::CONGESTION_AVOIDANCE);
        }
        break;

    case CongestionState::CONGESTION_AVOIDANCE:
        // Linear growth: cwnd += 1/cwnd for each ACK
        // (effectively increases cwnd by 1 each RTT)
        acks_in_avoidance_++;
        if (acks_in_avoidance_ >= cwnd_) {
            cwnd_++;
            acks_in_avoidance_ = 0;
        }
        break;

    case CongestionState::FAST_RECOVERY:
        // Each additional ACK beyond the 3 dup acks inflates the window
        // Once the retransmitted packet is ACKed, exit fast recovery
        cwnd_ = ssthresh_;
        transition_to(CongestionState::CONGESTION_AVOIDANCE);
        break;
    }

    // Cap at maximum
    cwnd_ = std::min(cwnd_, MAX_WINDOW_SIZE);
}

void CongestionControl::on_duplicate_acks() {
    // Fast retransmit triggered by 3 duplicate ACKs
    // This indicates a single packet loss (not severe congestion)
    ssthresh_ = std::max(cwnd_ / 2, INITIAL_WINDOW_SIZE);
    cwnd_ = ssthresh_ + DUPLICATE_ACK_THRESHOLD;  // Inflate for packets in flight
    transition_to(CongestionState::FAST_RECOVERY);
}

void CongestionControl::on_timeout() {
    // Timeout indicates severe congestion
    // Reset to slow start with reduced threshold
    ssthresh_ = std::max(cwnd_ / 2, INITIAL_WINDOW_SIZE);
    cwnd_ = INITIAL_WINDOW_SIZE;  // Reset to initial
    acks_in_avoidance_ = 0;
    transition_to(CongestionState::SLOW_START);
}

void CongestionControl::transition_to(CongestionState new_state) {
    state_ = new_state;
    if (new_state == CongestionState::CONGESTION_AVOIDANCE) {
        acks_in_avoidance_ = 0;
    }
}

} // namespace rudp
