#pragma once

#include "common.h"
#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace rudp {

/// A single timer entry in the wheel.
struct TimerEntry {
    uint32_t id;                // Identifier (typically seq_num)
    TimePoint expiry;           // When this timer fires
    std::function<void(uint32_t)> callback;  // Called on expiry
};

/// Hashed Timing Wheel for efficient timeout management.
///
/// Instead of iterating all pending packets every tick, the timer wheel
/// hashes expiry times into slots. Only the current slot is checked each tick.
///
/// Complexity:
///   - Insert: O(1)
///   - Cancel: O(n) per slot (amortized O(1) with small slot sizes)
///   - Tick:   O(slot_size) — only processes timers in the current slot
///
/// This is far more efficient than a priority queue for managing thousands
/// of retransmission timers with similar expiry times.
class TimerWheel {
public:
    TimerWheel();

    /// Schedule a timer to fire after `delay` from now.
    /// @param id Unique identifier for this timer (e.g., sequence number)
    /// @param delay Time until the timer should fire
    /// @param callback Function called when timer expires
    void schedule(uint32_t id, Duration delay, std::function<void(uint32_t)> callback);

    /// Cancel a timer by ID. Returns true if found and cancelled.
    bool cancel(uint32_t id);

    /// Advance the wheel and fire any expired timers.
    /// Should be called at regular intervals (TIMER_TICK_US).
    /// @param now Current time
    /// @return Number of timers fired
    size_t advance(TimePoint now);

    /// Get the number of active timers.
    size_t active_count() const { return active_timers_; }

    /// Check if a timer with the given ID exists.
    bool has_timer(uint32_t id) const;

private:
    size_t slot_for_time(TimePoint t) const;

    std::array<std::vector<TimerEntry>, TIMER_WHEEL_SLOTS> slots_;
    TimePoint start_time_;
    size_t current_slot_;
    size_t active_timers_;
};

} // namespace rudp
