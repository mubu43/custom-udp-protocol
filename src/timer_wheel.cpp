#include "timer_wheel.h"

#include <algorithm>

namespace rudp {

TimerWheel::TimerWheel()
    : start_time_(Clock::now())
    , current_slot_(0)
    , active_timers_(0)
{
}

void TimerWheel::schedule(uint32_t id, Duration delay, std::function<void(uint32_t)> callback) {
    TimePoint expiry = Clock::now() + delay;
    size_t slot = slot_for_time(expiry);

    slots_[slot].push_back(TimerEntry{id, expiry, std::move(callback)});
    active_timers_++;
}

bool TimerWheel::cancel(uint32_t id) {
    // Search all slots for the timer (could optimize with an index)
    for (auto& slot : slots_) {
        auto it = std::find_if(slot.begin(), slot.end(),
            [id](const TimerEntry& entry) { return entry.id == id; });
        if (it != slot.end()) {
            // Swap-and-pop for O(1) removal
            std::swap(*it, slot.back());
            slot.pop_back();
            active_timers_--;
            return true;
        }
    }
    return false;
}

size_t TimerWheel::advance(TimePoint now) {
    size_t fired = 0;
    size_t target_slot = slot_for_time(now);

    // Process all slots from current to target (handles wrap-around)
    while (current_slot_ != target_slot) {
        auto& slot = slots_[current_slot_];

        // Fire all expired timers in this slot
        auto it = slot.begin();
        while (it != slot.end()) {
            if (it->expiry <= now) {
                auto callback = std::move(it->callback);
                uint32_t timer_id = it->id;

                // Remove by swapping with last
                std::swap(*it, slot.back());
                slot.pop_back();
                active_timers_--;

                // Fire callback
                if (callback) {
                    callback(timer_id);
                }
                fired++;
                // Don't advance iterator since we swapped in a new element
            } else {
                ++it;
            }
        }

        current_slot_ = (current_slot_ + 1) % TIMER_WHEEL_SLOTS;
    }

    // Also check the target slot for expired entries
    auto& slot = slots_[current_slot_];
    auto it = slot.begin();
    while (it != slot.end()) {
        if (it->expiry <= now) {
            auto callback = std::move(it->callback);
            uint32_t timer_id = it->id;

            std::swap(*it, slot.back());
            slot.pop_back();
            active_timers_--;

            if (callback) {
                callback(timer_id);
            }
            fired++;
        } else {
            ++it;
        }
    }

    return fired;
}

bool TimerWheel::has_timer(uint32_t id) const {
    for (const auto& slot : slots_) {
        for (const auto& entry : slot) {
            if (entry.id == id) {
                return true;
            }
        }
    }
    return false;
}

size_t TimerWheel::slot_for_time(TimePoint t) const {
    auto elapsed = std::chrono::duration_cast<Microseconds>(t - start_time_);
    size_t ticks = static_cast<size_t>(elapsed.count()) / TIMER_TICK_US;
    return ticks % TIMER_WHEEL_SLOTS;
}

} // namespace rudp
