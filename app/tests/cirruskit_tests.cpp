#include "cirruskit/cirrus_spring.h"
#include "cirruskit/menu_hover_controller.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace cirruskit;

namespace {

int g_failures = 0;

void
expect_true(bool cond, const char* msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void
test_spring_convergence_presets()
{
    const SpringConfig presets[] = {kSpringSnappy, kSpringSmooth, kSpringBouncy};
    for (const auto& cfg : presets) {
        Spring s{};
        s.snap(0.0f);
        s.set_target(1.0f, cfg);

        int steps = 0;
        bool running = true;
        while (running && steps < 600) {
            running = s.step(1.0f / 120.0f);
            ++steps;
        }
        expect_true(!running, "spring should settle cleanly within 5s");
        expect_true(std::fabs(s.value - 1.0f) < 1e-4f, "spring should converge exactly to target");
        expect_true(std::fabs(s.velocity) < 1e-4f, "settled spring velocity must be zero");
    }
}

void
test_spring_refresh_rate_invariance()
{
    // Verify 60Hz, 120Hz ProMotion, and 240Hz displays produce matching trajectories
    Spring s60{}, s120{}, s240{};
    s60.set_target(1.0f, kSpringSmooth);
    s120.set_target(1.0f, kSpringSmooth);
    s240.set_target(1.0f, kSpringSmooth);

    for (int i = 0; i < 12; ++i) s60.step(1.0f / 60.0f);
    for (int i = 0; i < 24; ++i) s120.step(1.0f / 120.0f);
    for (int i = 0; i < 48; ++i) s240.step(1.0f / 240.0f);

    expect_true(std::fabs(s60.value - s120.value) < 0.005f, "60Hz and 120Hz spring trajectories match");
    expect_true(std::fabs(s120.value - s240.value) < 0.002f, "120Hz and 240Hz spring trajectories match");
}

void
test_spring_velocity_retargeting()
{
    Spring s{};
    s.snap(0.0f);
    s.set_target(1.0f, kSpringSnappy);
    for (int i = 0; i < 10; ++i) s.step(1.0f / 120.0f);
    const float mid_vel = s.velocity;
    expect_true(mid_vel > 0.5f, "spring accelerates toward target");

    // Retarget mid-flight: velocity must be preserved smoothly (no discontinuity)
    s.set_target(0.0f);
    expect_true(std::fabs(s.velocity - mid_vel) < 1e-6f, "retargeting preserves velocity");

    int steps = 0;
    while (s.step(1.0f / 120.0f) && steps < 600) ++steps;
    expect_true(std::fabs(s.value) < 1e-4f, "retargeted spring settles back to 0");
}

void
test_safe_triangle_geometry_right_submenu()
{
    // Parent menu [0..220] x [0..320]; submenu on right [220..410] x [115..295]
    const MenuRect sub{220.0, 115.0, 190.0, 180.0};
    const MenuPoint origin{110.0, 133.0, 0};

    // Diagonal down-right toward lower submenu items -> inside safe triangle
    expect_true(
        is_aiming_toward_submenu(origin, MenuPoint{150.0, 180.0, 20000}, sub, true, 12.0),
        "diagonal down-right stays inside right-submenu safe triangle");

    // Diagonal up-right toward upper submenu edge -> inside safe triangle
    expect_true(
        is_aiming_toward_submenu(origin, MenuPoint{170.0, 118.0, 20000}, sub, true, 12.0),
        "diagonal up-right stays inside right-submenu safe triangle");

    // Straight down onto sibling row -> immediately outside safe triangle
    expect_true(
        !is_aiming_toward_submenu(origin, MenuPoint{110.0, 160.0, 20000}, sub, true, 12.0),
        "straight down exits right-submenu safe triangle immediately");

    // Slight accidental rightward wobble while going almost straight down -> outside
    expect_true(
        !is_aiming_toward_submenu(origin, MenuPoint{111.0, 160.0, 20000}, sub, true, 12.0),
        "steep downward movement exits right-submenu safe triangle");

    // Moving left (away from submenu) -> outside
    expect_true(
        !is_aiming_toward_submenu(origin, MenuPoint{95.0, 135.0, 20000}, sub, true, 12.0),
        "moving left away from right-submenu exits safe triangle");

    // Overlapping border (submenu x=216 while cursor starts at x=218) should not invert
    expect_true(
        is_aiming_toward_submenu(MenuPoint{218.0, 133.0, 0}, MenuPoint{220.0, 140.0, 10000},
                                 MenuRect{216.0, 115.0, 190.0, 180.0}, true, 12.0),
        "slightly overlapping right submenu does not collapse safe triangle");
}

void
test_safe_triangle_geometry_left_submenu()
{
    // Submenu flipped to the left: [-196..0] x [40..280]
    const MenuRect sub{-196.0, 40.0, 196.0, 240.0};
    const MenuPoint origin{110.0, 80.0, 0};

    // Diagonal down-left -> inside
    expect_true(
        is_aiming_toward_submenu(origin, MenuPoint{60.0, 150.0, 20000}, sub, false, 12.0),
        "diagonal down-left stays inside left-submenu safe triangle");

    // Straight down -> outside
    expect_true(
        !is_aiming_toward_submenu(origin, MenuPoint{110.0, 110.0, 20000}, sub, false, 12.0),
        "straight down exits left-submenu safe triangle");

    // Moving right (away from left submenu) -> outside
    expect_true(
        !is_aiming_toward_submenu(origin, MenuPoint{130.0, 90.0, 20000}, sub, false, 12.0),
        "moving right away from left-submenu exits safe triangle");
}

void
test_safe_triangle_tracker_sequences()
{
    const MenuRect sub{220.0, 115.0, 190.0, 180.0};
    SafeTriangleTracker tracker;
    tracker.anchor_at(MenuPoint{100.0, 133.0, 100000}, true);

    // Smooth diagonal travel across 3 sibling rows toward submenu stays locked
    expect_true(
        tracker.should_hold_submenu(MenuPoint{130.0, 155.0, 116000}, sub, true, 12.0),
        "tracker holds submenu on diagonal step 1");
    expect_true(
        tracker.should_hold_submenu(MenuPoint{165.0, 182.0, 132000}, sub, true, 12.0),
        "tracker holds submenu on diagonal step 2");
    expect_true(
        tracker.should_hold_submenu(MenuPoint{205.0, 210.0, 148000}, sub, true, 12.0),
        "tracker holds submenu on diagonal step 3");

    // Mid-flight change of mind: retreating left releases immediately
    expect_true(
        !tracker.should_hold_submenu(MenuPoint{195.0, 212.0, 164000}, sub, true, 12.0),
        "tracker releases immediately when retreating away from submenu");

    // Mid-flight pure vertical escape (> 22px down with zero horizontal progress) releases
    tracker.anchor_at(MenuPoint{100.0, 133.0, 200000}, true);
    expect_true(
        tracker.should_hold_submenu(MenuPoint{130.0, 150.0, 216000}, sub, true, 12.0),
        "tracker locks on initial diagonal movement");
    expect_true(
        !tracker.should_hold_submenu(MenuPoint{130.0, 175.0, 232000}, sub, true, 12.0),
        "tracker releases on pure vertical movement after diagonal start");
}

} // namespace

int
main()
{
    test_spring_convergence_presets();
    test_spring_refresh_rate_invariance();
    test_spring_velocity_retargeting();
    test_safe_triangle_geometry_right_submenu();
    test_safe_triangle_geometry_left_submenu();
    test_safe_triangle_tracker_sequences();

    if (g_failures == 0) {
        std::printf("cirruskit_tests: ALL PASSED\n");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "cirruskit_tests: %d failure(s)\n", g_failures);
    return EXIT_FAILURE;
}
