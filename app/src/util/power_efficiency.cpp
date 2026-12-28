#include "util/power_efficiency.h"

#include "util/adaptive_refresh.h"

#include <atomic>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib.h>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <time.h>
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

void
probe_power_supply_dir(const char* power_supply_dir, bool& out_has_battery, bool& out_on_battery) noexcept
{
    out_has_battery = false;
    out_on_battery = false;
    if (!power_supply_dir || !power_supply_dir[0]) {
        return;
    }
    DIR* dir = opendir(power_supply_dir);
    if (!dir) {
        return;
    }

    bool found_system_battery = false;
    bool any_battery_discharging = false;
    bool any_mains_online = false;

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
        if (!read_small_file_trimmed(base + "/type", buf, sizeof(buf))) {
            continue;
        }

        if (equals_ignore_case(buf, "Battery")) {
            found_system_battery = true;
            if (read_small_file_trimmed(base + "/status", buf, sizeof(buf))) {
                if (equals_ignore_case(buf, "Discharging")) {
                    any_battery_discharging = true;
                }
            }
        } else if (equals_ignore_case(buf, "Mains") ||
                   equals_ignore_case(buf, "USB") ||
                   equals_ignore_case(buf, "USB_PD") ||
                   equals_ignore_case(buf, "USB_C") ||
                   equals_ignore_case(buf, "USB_DCP") ||
                   equals_ignore_case(buf, "USB_CDP")) {
            if (read_small_file_trimmed(base + "/online", buf, sizeof(buf))) {
                if (std::string_view(buf) == "1") {
                    any_mains_online = true;
                }
            }
        }
    }

    closedir(dir);
    out_has_battery = found_system_battery;
    out_on_battery = found_system_battery && any_battery_discharging && !any_mains_online;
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

struct AsyncInitContext {
    uint64_t generation = 0;
};

void
destroy_async_init_context(gpointer data)
{
    delete static_cast<AsyncInitContext*>(data);
}

struct PowerManager {
    std::atomic<uint8_t> state_bits{0};
    std::mutex mutex;
    bool initialized = false;
    uint64_t init_generation = 0;
    bool force_power_saver = false;
    bool has_battery = false;
    GPowerProfileMonitor* monitor = nullptr;
    gulong monitor_handler_id = 0;
    guint monitor_init_idle_id = 0;
    guint battery_poll_source_id = 0;
    GCancellable* dbus_cancellable = nullptr;
    GDBusProxy* upower_proxy = nullptr;
    gulong upower_props_sig = 0;
    GDBusConnection* system_bus = nullptr;
    guint login1_sub_id = 0;
    ListenerId next_listener_id = 1;
    std::unordered_map<ListenerId, PowerStateCallback> listeners;
    ListenerId next_resume_listener_id = 1;
    std::unordered_map<ListenerId, ResumeCallback> resume_listeners;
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

    if (update_on_battery) {
        dew::adaptive_refresh::global_controller().set_on_battery_override(
            next_state.on_battery ? 1 : 0);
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
        if (!mgr.initialized || !mgr.has_battery || mgr.upower_proxy != nullptr) {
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

void
on_upower_properties_changed(
    GDBusProxy* /*proxy*/,
    GVariant* changed_properties,
    GStrv /*invalidated_properties*/,
    gpointer /*user_data*/)
{
    if (!changed_properties) {
        return;
    }
    {
        auto& mgr = manager();
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (!mgr.initialized) {
            return;
        }
    }
    gboolean on_battery = FALSE;
    if (g_variant_lookup(changed_properties, "OnBattery", "b", &on_battery)) {
        update_state_and_notify(
            true, on_battery != FALSE,
            false, false,
            false, false);
    }
}

void
on_upower_proxy_ready(GObject* /*source_object*/, GAsyncResult* res, gpointer user_data)
{
    std::unique_ptr<AsyncInitContext> ctx(static_cast<AsyncInitContext*>(user_data));

    GError* err = nullptr;
    GDBusProxy* proxy = g_dbus_proxy_new_for_bus_finish(res, &err);
    const bool cancelled = err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    if (err) {
        g_error_free(err);
    }
    if (cancelled) {
        if (proxy) {
            g_object_unref(proxy);
        }
        return;
    }

    bool upower_usable = false;
    bool upower_on_battery = false;
    if (proxy) {
        char* owner = g_dbus_proxy_get_name_owner(proxy);
        if (owner) {
            g_free(owner);
            GVariant* prop = g_dbus_proxy_get_cached_property(proxy, "OnBattery");
            if (prop) {
                if (g_variant_is_of_type(prop, G_VARIANT_TYPE_BOOLEAN)) {
                    upower_on_battery = (g_variant_get_boolean(prop) != FALSE);
                    upower_usable = true;
                }
                g_variant_unref(prop);
            }
        }
    }

    auto& mgr = manager();
    if (upower_usable) {
        const gulong props_sig = g_signal_connect(
            proxy,
            "g-properties-changed",
            G_CALLBACK(on_upower_properties_changed),
            nullptr);

        guint old_poll_source_id = 0;
        bool accepted = false;
        {
            std::lock_guard<std::mutex> lock(mgr.mutex);
            if (mgr.initialized && mgr.init_generation == ctx->generation) {
                mgr.upower_proxy = proxy;
                mgr.upower_props_sig = props_sig;
                old_poll_source_id = mgr.battery_poll_source_id;
                mgr.battery_poll_source_id = 0;
                accepted = true;
            }
        }

        if (!accepted) {
            g_signal_handler_disconnect(proxy, props_sig);
            g_object_unref(proxy);
            return;
        }
        if (old_poll_source_id != 0) {
            g_source_remove(old_poll_source_id);
        }

        update_state_and_notify(
            true, upower_on_battery,
            false, false,
            false, false);
        return;
    }

    if (proxy) {
        g_object_unref(proxy);
    }

    // UPower unavailable on this system: fall back to 30 s sysfs polling if a system battery exists.
    std::lock_guard<std::mutex> lock(mgr.mutex);
    if (mgr.initialized &&
        mgr.init_generation == ctx->generation &&
        mgr.has_battery &&
        mgr.battery_poll_source_id == 0 &&
        mgr.upower_proxy == nullptr) {
        mgr.battery_poll_source_id = g_timeout_add_seconds_full(
            G_PRIORITY_LOW,
            kBatteryPollIntervalSec,
            on_battery_poll_tick,
            nullptr,
            nullptr);
    }
}

void
on_prepare_for_sleep_signal(
    GDBusConnection* /*connection*/,
    const gchar* /*sender_name*/,
    const gchar* /*object_path*/,
    const gchar* /*interface_name*/,
    const gchar* /*signal_name*/,
    GVariant* parameters,
    gpointer /*user_data*/)
{
    if (!parameters || !g_variant_is_of_type(parameters, G_VARIANT_TYPE("(b)"))) {
        return;
    }

    gboolean going_to_sleep = FALSE;
    g_variant_get(parameters, "(b)", &going_to_sleep);
    if (going_to_sleep != FALSE) {
        return;
    }

    auto& mgr = manager();
    bool forced = false;
    bool has_battery = false;
    GDBusProxy* upower_ref = nullptr;
    GPowerProfileMonitor* monitor_ref = nullptr;
    std::vector<ResumeCallback> resume_cbs;

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (!mgr.initialized) {
            return;
        }
        forced = mgr.force_power_saver;
        has_battery = mgr.has_battery;
        if (mgr.upower_proxy) {
            upower_ref = G_DBUS_PROXY(g_object_ref(mgr.upower_proxy));
        }
        if (mgr.monitor) {
            monitor_ref = G_POWER_PROFILE_MONITOR(g_object_ref(mgr.monitor));
        }
        resume_cbs.reserve(mgr.resume_listeners.size());
        for (const auto& [id, cb] : mgr.resume_listeners) {
            (void)id;
            if (cb) {
                resume_cbs.push_back(cb);
            }
        }
    }

    bool have_battery_reading = false;
    bool on_battery = false;
    if (has_battery) {
        on_battery = dew::adaptive_refresh::detect_on_battery_in_dir(kPowerSupplyDir);
        have_battery_reading = true;
    } else if (upower_ref) {
        GVariant* prop = g_dbus_proxy_get_cached_property(upower_ref, "OnBattery");
        if (prop) {
            if (g_variant_is_of_type(prop, G_VARIANT_TYPE_BOOLEAN)) {
                on_battery = (g_variant_get_boolean(prop) != FALSE);
                have_battery_reading = true;
            }
            g_variant_unref(prop);
        }
    }
    if (upower_ref) {
        g_object_unref(upower_ref);
    }

    bool have_saver_reading = false;
    bool os_saver = false;
    if (monitor_ref) {
        os_saver = g_power_profile_monitor_get_power_saver_enabled(monitor_ref) != FALSE;
        have_saver_reading = true;
        g_object_unref(monitor_ref);
    }

    if (have_battery_reading || have_saver_reading) {
        update_state_and_notify(
            have_battery_reading, on_battery,
            have_saver_reading, forced || os_saver,
            false, false);
    }

    for (const auto& cb : resume_cbs) {
        cb();
    }
}

void
on_system_bus_ready(GObject* /*source_object*/, GAsyncResult* res, gpointer user_data)
{
    std::unique_ptr<AsyncInitContext> ctx(static_cast<AsyncInitContext*>(user_data));

    GError* err = nullptr;
    GDBusConnection* conn = g_bus_get_finish(res, &err);
    if (err) {
        g_error_free(err);
    }
    if (!conn) {
        return;
    }

    const guint sub_id = g_dbus_connection_signal_subscribe(
        conn,
        "org.freedesktop.login1",
        "org.freedesktop.login1.Manager",
        "PrepareForSleep",
        "/org/freedesktop/login1",
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_prepare_for_sleep_signal,
        nullptr,
        nullptr);

    auto& mgr = manager();
    bool accepted = false;
    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (mgr.initialized && mgr.init_generation == ctx->generation) {
            mgr.system_bus = conn;
            mgr.login1_sub_id = sub_id;
            accepted = true;
        }
    }

    if (!accepted) {
        if (sub_id != 0) {
            g_dbus_connection_signal_unsubscribe(conn, sub_id);
        }
        g_object_unref(conn);
    }
}

gboolean
on_deferred_power_profile_monitor_init(gpointer user_data)
{
    const auto* ctx = static_cast<const AsyncInitContext*>(user_data);
    auto& mgr = manager();

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (!mgr.initialized || mgr.init_generation != ctx->generation) {
            return G_SOURCE_REMOVE;
        }
        mgr.monitor_init_idle_id = 0;
    }

    GPowerProfileMonitor* monitor = g_power_profile_monitor_dup_default();
    if (!monitor) {
        return G_SOURCE_REMOVE;
    }

    const bool os_power_saver = g_power_profile_monitor_get_power_saver_enabled(monitor) != FALSE;
    const gulong handler_id = g_signal_connect(
        monitor,
        "notify::power-saver-enabled",
        G_CALLBACK(on_power_saver_notify),
        nullptr);

    bool accepted = false;
    bool forced = false;
    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (mgr.initialized && mgr.init_generation == ctx->generation) {
            mgr.monitor = monitor;
            mgr.monitor_handler_id = handler_id;
            forced = mgr.force_power_saver;
            accepted = true;
        }
    }

    if (!accepted) {
        if (handler_id != 0) {
            g_signal_handler_disconnect(monitor, handler_id);
        }
        g_object_unref(monitor);
        return G_SOURCE_REMOVE;
    }

    update_state_and_notify(
        false, false,
        true, forced || os_power_saver,
        false, false);

    return G_SOURCE_REMOVE;
}

} // namespace

void
init()
{
    auto& mgr = manager();
    uint64_t generation = 0;
    GCancellable* cancellable = nullptr;

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        if (mgr.initialized) {
            return;
        }
        mgr.initialized = true;
        generation = ++mgr.init_generation;
        mgr.force_power_saver = is_force_power_saver_env_enabled();
        cancellable = g_cancellable_new();
        mgr.dbus_cancellable = G_CANCELLABLE(g_object_ref(cancellable));
    }

    bool has_battery = false;
    bool on_battery = false;
    probe_power_supply_dir(kPowerSupplyDir, has_battery, on_battery);

    bool forced = false;
    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        mgr.has_battery = has_battery;
        mgr.battery_poll_source_id = 0;
        forced = mgr.force_power_saver;
        mgr.monitor_init_idle_id = g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            on_deferred_power_profile_monitor_init,
            new AsyncInitContext{generation},
            destroy_async_init_context);
    }

    // Immediately push initial battery + forced power-saver state (and set adaptive_refresh
    // battery override so it never spawns duplicate 30 s sysfs polling).
    // GPowerProfileMonitor D-Bus proxy init runs on idle so cold launch never stalls before first paint.
    update_state_and_notify(
        true, on_battery,
        true, forced,
        false, false);

    // Connect asynchronously to UPower for event-driven OnBattery updates; only fall
    // back to 30 s sysfs polling if UPower is unavailable.
    g_dbus_proxy_new_for_bus(
        G_BUS_TYPE_SYSTEM,
        G_DBUS_PROXY_FLAGS_NONE,
        nullptr,
        "org.freedesktop.UPower",
        "/org/freedesktop/UPower",
        "org.freedesktop.UPower",
        cancellable,
        on_upower_proxy_ready,
        new AsyncInitContext{generation});

    // Subscribe asynchronously to systemd-logind PrepareForSleep for resume notifications.
    g_bus_get(
        G_BUS_TYPE_SYSTEM,
        cancellable,
        on_system_bus_ready,
        new AsyncInitContext{generation});

    g_object_unref(cancellable);
}

void
shutdown()
{
    auto& mgr = manager();
    GPowerProfileMonitor* monitor = nullptr;
    gulong handler_id = 0;
    guint monitor_init_idle_id = 0;
    guint poll_source_id = 0;
    GCancellable* cancellable = nullptr;
    GDBusProxy* upower_proxy = nullptr;
    gulong upower_props_sig = 0;
    GDBusConnection* system_bus = nullptr;
    guint login1_sub_id = 0;

    {
        std::lock_guard<std::mutex> lock(mgr.mutex);
        mgr.initialized = false;
        ++mgr.init_generation;
        mgr.force_power_saver = false;
        mgr.has_battery = false;

        monitor = mgr.monitor;
        mgr.monitor = nullptr;
        handler_id = mgr.monitor_handler_id;
        mgr.monitor_handler_id = 0;

        monitor_init_idle_id = mgr.monitor_init_idle_id;
        mgr.monitor_init_idle_id = 0;

        poll_source_id = mgr.battery_poll_source_id;
        mgr.battery_poll_source_id = 0;

        cancellable = mgr.dbus_cancellable;
        mgr.dbus_cancellable = nullptr;

        upower_proxy = mgr.upower_proxy;
        mgr.upower_proxy = nullptr;
        upower_props_sig = mgr.upower_props_sig;
        mgr.upower_props_sig = 0;

        system_bus = mgr.system_bus;
        mgr.system_bus = nullptr;
        login1_sub_id = mgr.login1_sub_id;
        mgr.login1_sub_id = 0;

        mgr.listeners.clear();
        mgr.resume_listeners.clear();
        mgr.state_bits.store(0, std::memory_order_release);
    }

    if (cancellable) {
        g_cancellable_cancel(cancellable);
        g_object_unref(cancellable);
    }
    if (monitor_init_idle_id != 0) {
        g_source_remove(monitor_init_idle_id);
    }
    if (poll_source_id != 0) {
        g_source_remove(poll_source_id);
    }
    if (upower_proxy) {
        if (upower_props_sig != 0) {
            g_signal_handler_disconnect(upower_proxy, upower_props_sig);
        }
        g_object_unref(upower_proxy);
    }
    if (system_bus) {
        if (login1_sub_id != 0) {
            g_dbus_connection_signal_unsubscribe(system_bus, login1_sub_id);
        }
        g_object_unref(system_bus);
    }
    if (monitor) {
        if (handler_id != 0) {
            g_signal_handler_disconnect(monitor, handler_id);
        }
        g_object_unref(monitor);
    }
    dew::adaptive_refresh::set_low_power_mode(false);
    dew::adaptive_refresh::global_controller().set_on_battery_override(-1);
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

ListenerId
subscribe_resume(ResumeCallback cb)
{
    if (!cb) {
        return 0;
    }
    auto& mgr = manager();
    std::lock_guard<std::mutex> lock(mgr.mutex);
    const ListenerId id = mgr.next_resume_listener_id++;
    mgr.resume_listeners.emplace(id, std::move(cb));
    return id;
}

void
unsubscribe_resume(ListenerId id)
{
    if (id == 0) {
        return;
    }
    auto& mgr = manager();
    std::lock_guard<std::mutex> lock(mgr.mutex);
    mgr.resume_listeners.erase(id);
}

int64_t
boottime_us() noexcept
{
#if defined(CLOCK_BOOTTIME)
    struct timespec ts{};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1'000'000LL +
               static_cast<int64_t>(ts.tv_nsec / 1000L);
    }
#endif
    return static_cast<int64_t>(g_get_monotonic_time());
}

int
compute_idle_tab_discard_minutes(
    const PowerState& state,
    bool high_memory_pressure,
    bool hidden_space) noexcept
{
    if (state.is_aggressive()) {
        return hidden_space ? 2 : 5;
    }
    if (state.on_battery || high_memory_pressure) {
        return hidden_space ? 3 : 10;
    }
    return hidden_space ? 10 : 30;
}

} // namespace cirrus::power
