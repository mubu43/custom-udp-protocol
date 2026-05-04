#pragma once

#include <cstdint>
#include <cstddef>
#include <chrono>

namespace rudp {

// Clock type used throughout the protocol
using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Duration = Clock::duration;
using Microseconds = std::chrono::microseconds;
using Milliseconds = std::chrono::milliseconds;

// Protocol constants
constexpr size_t MAX_PAYLOAD_SIZE = 1400;       // Safe MTU minus headers
constexpr size_t MAX_PACKET_SIZE = 1500;        // Ethernet MTU
constexpr uint32_t INITIAL_WINDOW_SIZE = 4;     // Initial sliding window
constexpr uint32_t MAX_WINDOW_SIZE = 256;       // Maximum window size
constexpr uint32_t INITIAL_RTT_US = 10000;      // Initial RTT estimate (10ms)
constexpr uint32_t MIN_RTO_US = 1000;           // Minimum retransmission timeout (1ms)
constexpr uint32_t MAX_RTO_US = 5000000;        // Maximum retransmission timeout (5s)
constexpr uint32_t MAX_RETRANSMISSIONS = 10;    // Max retries before connection failure
constexpr uint32_t DUPLICATE_ACK_THRESHOLD = 3; // Trigger fast retransmit

// Timer wheel constants
constexpr size_t TIMER_WHEEL_SLOTS = 512;       // Number of slots in timer wheel
constexpr uint32_t TIMER_TICK_US = 100;         // Timer resolution (100μs)

} // namespace rudp
