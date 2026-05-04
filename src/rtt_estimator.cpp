#include "rtt_estimator.h"

#include <algorithm>

namespace rudp {

RttEstimator::RttEstimator()
    : srtt_us_(INITIAL_RTT_US)
    , rttvar_us_(INITIAL_RTT_US / 2)
    , rto_us_(INITIAL_RTT_US * 3)
    , has_sample_(false)
{
}

void RttEstimator::add_sample(uint32_t rtt_us) {
    if (!has_sample_) {
        // First measurement (RFC 6298 Section 2.2)
        srtt_us_ = rtt_us;
        rttvar_us_ = rtt_us / 2;
        has_sample_ = true;
    } else {
        // Subsequent measurements (RFC 6298 Section 2.3)
        // RTTVAR = (1 - beta) * RTTVAR + beta * |SRTT - R|
        //        = 3/4 * RTTVAR + 1/4 * |SRTT - R|
        int32_t diff = static_cast<int32_t>(srtt_us_) - static_cast<int32_t>(rtt_us);
        uint32_t abs_diff = static_cast<uint32_t>(diff < 0 ? -diff : diff);
        rttvar_us_ = (3 * rttvar_us_ + abs_diff) / 4;

        // SRTT = (1 - alpha) * SRTT + alpha * R
        //      = 7/8 * SRTT + 1/8 * R
        srtt_us_ = (7 * srtt_us_ + rtt_us) / 8;
    }

    // RTO = SRTT + 4 * RTTVAR
    rto_us_ = srtt_us_ + 4 * rttvar_us_;

    // Clamp RTO to [MIN_RTO, MAX_RTO]
    rto_us_ = std::clamp(rto_us_, MIN_RTO_US, MAX_RTO_US);
}

void RttEstimator::on_timeout() {
    // Exponential backoff: double the RTO
    rto_us_ = std::min(rto_us_ * 2, MAX_RTO_US);
}

void RttEstimator::reset() {
    srtt_us_ = INITIAL_RTT_US;
    rttvar_us_ = INITIAL_RTT_US / 2;
    rto_us_ = INITIAL_RTT_US * 3;
    has_sample_ = false;
}

} // namespace rudp
