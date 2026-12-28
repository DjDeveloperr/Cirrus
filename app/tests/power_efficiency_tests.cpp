#include <cstdio>
#include <cstdlib>

#include "util/adaptive_refresh.h"
#include "util/power_efficiency.h"

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::abort();                                                                \
        }                                                                                \
    } while (0)

namespace {

void
test_power_state_predicates()
{
    cirrus::power::PowerState ac_normal{false, false, false};
    CHECK(!ac_normal.should_save_power());
    CHECK(!ac_normal.is_aggressive());

    cirrus::power::PowerState on_batt{true, false, false};
    CHECK(on_batt.should_save_power());
    CHECK(!on_batt.is_aggressive());

    cirrus::power::PowerState os_saver{false, true, false};
    CHECK(os_saver.should_save_power());
    CHECK(os_saver.is_aggressive());

    cirrus::power::PowerState user_lpm{false, false, true};
    CHECK(user_lpm.should_save_power());
    CHECK(user_lpm.is_aggressive());
}

void
test_idle_tab_discard_policy()
{
    using cirrus::power::PowerState;
    using cirrus::power::compute_idle_tab_discard_minutes;

    // Default (2-arg backwards-compatible) and explicit hidden_space = false:
    // AC power + healthy RAM -> 30 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, false}, false) == 30);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, false}, false, false) == 30);

    // AC power + high memory pressure -> 10 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, false}, true) == 10);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, false}, true, false) == 10);

    // Battery + healthy RAM -> 10 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, false, false}, false) == 10);
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, false, false}, false, false) == 10);

    // Battery + high memory pressure -> 10 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, false, false}, true, false) == 10);

    // OS Power Saver -> 5 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, true, false}, false) == 5);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, true, false}, false, false) == 5);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, true, false}, true, false) == 5);

    // Explicit Low Power Mode -> 5 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, true}, false) == 5);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, true}, false, false) == 5);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, true}, true, false) == 5);

    // Battery + OS Power Saver + Low Power Mode + high pressure -> 5 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, true, true}, true) == 5);
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, true, true}, true, false) == 5);

    // Hidden space (hidden_space = true):
    // AC power + healthy RAM -> 10 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, false}, false, true) == 10);

    // AC power + high memory pressure -> 3 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, false}, true, true) == 3);

    // Battery + healthy RAM -> 3 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, false, false}, false, true) == 3);

    // Battery + high memory pressure -> 3 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, false, false}, true, true) == 3);

    // OS Power Saver -> 2 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, true, false}, false, true) == 2);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, true, false}, true, true) == 2);

    // Explicit Low Power Mode -> 2 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, true}, false, true) == 2);
    CHECK(compute_idle_tab_discard_minutes(PowerState{false, false, true}, true, true) == 2);

    // Battery + OS Power Saver + Low Power Mode + high pressure -> 2 minutes
    CHECK(compute_idle_tab_discard_minutes(PowerState{true, true, true}, true, true) == 2);
}

void
test_listener_notifications_and_low_power_mode()
{
    unsetenv("CIRRUS_FORCE_POWER_SAVER");
    cirrus::power::init();

    int callback_count = 0;
    cirrus::power::PowerState last_seen{};
    const auto id = cirrus::power::subscribe([&](const cirrus::power::PowerState& st) {
        ++callback_count;
        last_seen = st;
    });

    cirrus::power::set_low_power_mode(false);
    const int baseline_calls = callback_count;

    // Setting same value again should not spuriously notify.
    cirrus::power::set_low_power_mode(false);
    CHECK(callback_count == baseline_calls);

    // Toggling on notifies immediately.
    cirrus::power::set_low_power_mode(true);
    CHECK(callback_count == baseline_calls + 1);
    CHECK(last_seen.low_power_mode);
    CHECK(cirrus::power::should_save_power());
    CHECK(cirrus::power::is_aggressive());

    // Unsubscribing stops further notifications.
    cirrus::power::unsubscribe(id);
    cirrus::power::set_low_power_mode(false);
    CHECK(callback_count == baseline_calls + 1);

    cirrus::power::shutdown();
}

void
test_force_power_saver_env_override()
{
    setenv("CIRRUS_FORCE_POWER_SAVER", "1", 1);
    cirrus::power::init();
    CHECK(cirrus::power::current_state().power_saver_enabled);
    CHECK(cirrus::power::should_save_power());
    CHECK(cirrus::power::is_aggressive());
    CHECK(dew::adaptive_refresh::global_controller().snapshot(120.0, 0).low_power_mode);
    cirrus::power::shutdown();
    unsetenv("CIRRUS_FORCE_POWER_SAVER");
}

void
test_boottime_and_resume_subscription()
{
    const int64_t t1 = cirrus::power::boottime_us();
    const int64_t t2 = cirrus::power::boottime_us();
    CHECK(t1 > 0);
    CHECK(t2 >= t1);

    unsetenv("CIRRUS_FORCE_POWER_SAVER");
    cirrus::power::init();
    const auto id = cirrus::power::subscribe_resume([]() {});
    CHECK(id != 0);
    cirrus::power::unsubscribe_resume(id);
    cirrus::power::shutdown();
}

} // namespace

int
main()
{
    test_power_state_predicates();
    test_idle_tab_discard_policy();
    test_listener_notifications_and_low_power_mode();
    test_force_power_saver_env_override();
    test_boottime_and_resume_subscription();
    std::printf("All Cirrus power efficiency tests passed!\n");
    return 0;
}
