#include "util/power_efficiency.h"

#include "util/adaptive_refresh.h"

#include <atomic>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib.h>
#include <mutex>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cirrus::power {

namespace {

constexpr uint8_t kBitOnBattery = 1u << 0;
constexpr uint8_t kBitPowerSaver = 1u << 1;
constexpr uint8_t kBitLowPowerMode = 1u << 2;
constexpr const char* kPowerSupplyDir = "/sys/class/power_supply";
constexpr guint kBatteryPollIntervalSec = 30;

PowerState
decode_state(uint8_t bits) noexcept
{
    PowerState state{};
    state.on_battery = (bits & kBitOnBattery) != 0;
    state.power_saver_enabled = (bits & kBitPowerSaver) != 0;
    state.low_power_mode = (bits & kBitLowPowerMode) != 0;
    return state;
}

uint8_t
encode_state(const PowerState& state) noexcept
{
    uint8_t bits = 0;
    if (state.on_battery) {
        bits |= kBitOnBattery;
    }
    if (state.power_saver_enabled) {
        bits |= kBitPowerSaver;
    }
    if (state.low_power_mode) {
        bits |= kBitLowPowerMode;
    }
    return bits;
}

bool
starts_with(std::string_view text, std::string_view prefix) noexcept
{
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool
equals_ignore_case(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<unsigned char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<unsigned char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

bool
read_small_file_trimmed(const std::string& path, char* buf, size_t cap) noexcept
{
    if (cap < 2) {
        return false;
    }
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    size_t len = static_cast<size_t>(n);
    while (len > 0 &&
           (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
            buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
        --len;
    }
    buf[len] = '\0';
    return len > 0;
}

bool
has_system_battery_in_dir(const char* power_supply_dir) noexcept
{
    if (!power_supply_dir || !power_supply_dir[0]) {
        return false;
    }
    DIR* dir = opendir(power_supply_dir);
    if (!dir) {
        return false;
    }

    bool found_system_battery = false;
    while (struct dirent* entry = readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        // Skip peripheral HID / Logitech / Bluetooth batteries even if scope is absent.
        if (starts_with(name, "hid-") || starts_with(name, "hidpp_battery_")) {
            continue;
        }

        const std::string base = std::string(power_supply_dir) + "/" + entry->d_name;
        char buf[64];
        if (read_small_file_trimmed(base + "/scope", buf, sizeof(buf))) {
            if (equals_ignore_case(buf, "Device")) {
                continue;
            }
        }
        if (read_small_file_trimmed(base + "/type", buf, sizeof(buf))) {
            if (equals_ignore_case(buf, "Battery")) {
                found_system_battery = true;
                break;
            }
        }
    }

    closedir(dir);
    return found_system_battery;
}

bool
is_force_power_saver_env_enabled() noexcept
{
    const char* val = std::getenv("CIRRUS_FORCE_POWER_SAVER");
    if (!val || !val[0]) {
        return false;
    }
    const std::string_view sv(val);
    return sv == "1" || equals_ignore_case(sv, "true") ||
           equals_ignore_case(sv, "yes") || equals_ignore_case(sv, "on");
}

struct PowerManager {
    std::atomic<uint8_t> state_bits{0};
    std::mutex mutex;
    bool initialized = false;
    bool force_power_saver = false;
    bool has_battery = false;
    GPowerProfileMonitor* monitor = nullptr;
    gulong monitor_handler_id = 0;
    guint battery_poll_source_id = 0;
    ListenerId next_listener_id = 1;
    std::unordered_map<ListenerId, PowerStateCallback> listeners;
};

PowerManager&
manager()
{
    static PowerManager instance;
    return instance;
}

void
update_state_and_notify(
    bool update_on_battery,
    bool on_battery_val,
    bool update_power_saver,
    bool power_saver_val,
    bool update_low_power,
    bool low_power_val)
{
    auto& mgr = manager();
    PowerState next_state{};
    bool changed = false;
    std::vector<PowerStateCallback> callbacks;

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        const uint8_t prev_bits = mgr.state_bits.load(std::memory_order_relaxed);
        const PowerState prev_state = decode_state(prev_bits);
        next_state = prev_state;

        if (update_on_battery) {
            next_state.on_battery = on_battery_val;
        }
        if (update_power_saver) {
            next_state.power_saver_enabled = power_saver_val;
        }
        if (update_low_power) {
            next_state.low_power_mode = low_power_val;
        }

        const uint8_t next_bits = encode_state(next_state);
        if (next_bits != prev_bits) {
            mgr.state_bits.store(next_bits, std::memory_order_release);
            changed = true;
            callbacks.reserve(mgr.listeners.size());
            for (const auto& [id, cb] : mgr.listeners) {
                (void)id;
                if (cb) {
                    callbacks.push_back(cb);
                }
            }
        }
    }

    if (update_low_power || update_power_saver) {
        dew::adaptive_refresh::set_low_power_mode(next_state.is_aggressive());
    }

    if (changed) {
        for (const auto& cb : callbacks) {
            cb(next_state);
        }
    }
}

void
on_power_saver_notify(GObject* obj, GParamSpec*, gpointer)
{
    auto* monitor = G_POWER_PROFILE_MONITOR(obj);
    auto& mgr = manager();

    bool forced = false;
    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (!mgr.initialized) {
            return;
        }
        forced = mgr.force_power_saver;
    }

    const bool os_saver = g_power_profile_monitor_get_power_saver_enabled(monitor) != FALSE;
    update_state_and_notify(
        false, false,
        true, forced || os_saver,
        false, false);
}

gboolean
on_battery_poll_tick(gpointer)
{
    auto& mgr = manager();
    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (!mgr.initialized || !mgr.has_battery) {
            mgr.battery_poll_source_id = 0;
            return G_SOURCE_REMOVE;
        }
    }

    const bool on_battery = dew::adaptive_refresh::detect_on_battery_in_dir(kPowerSupplyDir);
    update_state_and_notify(
        true, on_battery,
        false, false,
        false, false);
    return G_SOURCE_CONTINUE;
}

} // namespace

void
init()
{
    auto& mgr = manager();

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (mgr.initialized) {
            return;
        }
        mgr.initialized = true;
        mgr.force_power_saver = is_force_power_saver_env_enabled();
    }

    GPowerProfileMonitor* monitor = g_power_profile_monitor_dup_default();
    gulong handler_id = 0;
    bool os_power_saver = false;
    if (monitor) {
        os_power_saver = g_power_profile_monitor_get_power_saver_enabled(monitor) != FALSE;
        handler_id = g_signal_connect(
            monitor,
            "notify::power-saver-enabled",
            G_CALLBACK(on_power_saver_notify),
            nullptr);
    }

    const bool has_battery = has_system_battery_in_dir(kPowerSupplyDir);
    const bool on_battery = has_battery
        ? dew::adaptive_refresh::detect_on_battery_in_dir(kPowerSupplyDir)
        : false;

    guint poll_source_id = 0;
    if (has_battery) {
        poll_source_id = g_timeout_add_seconds_full(
            G_PRIORITY_LOW,
            kBatteryPollIntervalSec,
            on_battery_poll_tick,
            nullptr,
            nullptr);
    }

    bool forced = false;
    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        mgr.monitor = monitor;
        mgr.monitor_handler_id = handler_id;
        mgr.has_battery = has_battery;
        mgr.battery_poll_source_id = poll_source_id;
        forced = mgr.force_power_saver;
    }

    update_state_and_notify(
        true, on_battery,
        true, forced || os_power_saver,
        false, false);
}

void
shutdown()
{
    auto& mgr = manager();
    GPowerProfileMonitor* monitor = nullptr;
    gulong handler_id = 0;
    guint poll_source_id = 0;

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        mgr.initialized = false;
        mgr.force_power_saver = false;
        mgr.has_battery = false;

        monitor = mgr.monitor;
        mgr.monitor = nullptr;
        handler_id = mgr.monitor_handler_id;
        mgr.monitor_handler_id = 0;

        poll_source_id = mgr.battery_poll_source_id;
        mgr.battery_poll_source_id = 0;

        mgr.listeners.clear();
        mgr.state_bits.store(0, std::memory_order_release);
    }

    if (poll_source_id != 0) {
        g_source_remove(poll_source_id);
    }
    if (monitor) {
        if (handler_id != 0) {
            g_signal_handler_disconnect(monitor, handler_id);
        }
        g_object_unref(monitor);
    }
    dew::adaptive_refresh::set_low_power_mode(false);
}

void
set_low_power_mode(bool enabled)
{
    update_state_and_notify(
        false, false,
        false, false,
        true, enabled);
}

PowerState
current_state()
{
    return decode_state(manager().state_bits.load(std::memory_order_acquire));
}

bool
should_save_power()
{
    return current_state().should_save_power();
}

bool
is_aggressive()
{
    return current_state().is_aggressive();
}

ListenerId
subscribe(PowerStateCallback cb)
{
    if (!cb) {
        return 0;
    }
    auto& mgr = manager();
    std::lock_guard<std::mutex> lock(mgr.mutex);
    const ListenerId id = mgr.next_listener_id++;
    mgr.listeners.emplace(id, std::move(cb));
    return id;
}

void
unsubscribe(ListenerId id)
{
    if (id == 0) {
        return;
    }
    auto& mgr = manager();
    std::lock_guard<std::mutex> lock(mgr.mutex);
    mgr.listeners.erase(id);
}

int
compute_idle_tab_discard_minutes(const PowerState& state, bool high_memory_pressure) noexcept
{
    if (state.is_aggressive()) {
        return 5;
    }
    if (state.on_battery || high_memory_pressure) {
        return 10;
    }
    return 30;
}

} // namespace cirrus::power
