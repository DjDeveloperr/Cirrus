#pragma once

#include <cstdint>
#include <functional>

namespace cirrus::power {

struct PowerState {
    bool on_battery = false;
    bool power_saver_enabled = false;
    bool low_power_mode = false;

    // True whenever the browser should actively reduce GPU/CPU power draw.
    bool should_save_power() const noexcept
    {
        return on_battery || power_saver_enabled || low_power_mode;
    }

    // True for aggressive power conservation (explicit Low Power Mode or OS Power Saver).
    bool is_aggressive() const noexcept
    {
        return low_power_mode || power_saver_enabled;
    }

    bool operator==(const PowerState&) const = default;
};

using ListenerId = uint64_t;
using PowerStateCallback = std::function<void(const PowerState&)>;
using ResumeCallback = std::function<void()>;

// Initialize GPowerProfileMonitor + event-driven UPower / login1 integration (idempotent, GTK main thread).
void init();
void shutdown();

// Update explicit user Low Power Mode setting (propagates to adaptive_refresh and all listeners).
void set_low_power_mode(bool enabled);

// Query current unified power state (cheap lock-free / cached read).
PowerState current_state();
bool should_save_power();
bool is_aggressive();

// Subscribe/unsubscribe to state changes on the GTK main loop.
ListenerId subscribe(PowerStateCallback cb);
void unsubscribe(ListenerId id);

// Subscribe/unsubscribe to system resume notifications (login1 PrepareForSleep(false)) on the GTK main loop.
ListenerId subscribe_resume(ResumeCallback cb);
void unsubscribe_resume(ListenerId id);

// Monotonic timestamp in microseconds that includes system suspend time (CLOCK_BOOTTIME),
// falling back to g_get_monotonic_time() if CLOCK_BOOTTIME is unavailable.
int64_t boottime_us() noexcept;

// Pure policy helper: compute background tab auto-suspend idle threshold (in minutes).
// Returns (visible space / hidden space):
//   5 /  2 min when explicit Low Power Mode or OS Power Saver is active
//  10 /  3 min when running on battery or under high system memory pressure
//  30 / 10 min on AC power with healthy available memory
int compute_idle_tab_discard_minutes(
    const PowerState& state,
    bool high_memory_pressure,
    bool hidden_space = false) noexcept;

} // namespace cirrus::power
