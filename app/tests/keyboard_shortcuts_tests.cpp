#include "accel/accel.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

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

const orion::ActionAccel*
find_action(const std::string& action_name)
{
    for (const auto& entry : orion::get_registered_accels()) {
        if (entry.action_name == action_name) {
            return &entry;
        }
    }
    return nullptr;
}

bool
action_has_accel(const orion::ActionAccel* entry, const std::string& accel_str)
{
    if (!entry) {
        return false;
    }
    const auto target = orion::normalize_accel_string(accel_str);
    if (!target.has_value()) {
        return false;
    }
    for (const auto& candidate : entry->accels) {
        const auto parsed = orion::normalize_accel_string(candidate);
        if (parsed.has_value() && *parsed == *target) {
            return true;
        }
    }
    return false;
}

bool
action_has_non_super_binding(const std::string& action_name)
{
    const auto* entry = find_action(action_name);
    if (!entry || entry->accels.empty()) {
        return false;
    }
    for (const auto& accel : entry->accels) {
        const auto parsed = orion::normalize_accel_string(accel);
        if (parsed.has_value() && (parsed->mods & GDK_SUPER_MASK) == 0) {
            return true;
        }
    }
    return false;
}

// Pure MRU index adjustment matching TabSwitcherModel::items-changed semantics:
// - Indices < position remain unchanged
// - Indices in [position, position + removed) are erased
// - Indices >= position + removed shift by (added - removed)
void
adjust_mru_indices_on_items_changed(
    std::vector<uint32_t>& mru_indices,
    uint32_t position,
    uint32_t removed,
    uint32_t added)
{
    auto it = mru_indices.begin();
    while (it != mru_indices.end()) {
        if (*it >= position && *it < position + removed) {
            it = mru_indices.erase(it);
        } else if (*it >= position + removed) {
            *it = static_cast<uint32_t>(
                static_cast<int64_t>(*it) + static_cast<int64_t>(added) - static_cast<int64_t>(removed));
            ++it;
        } else {
            ++it;
        }
    }
}

void
test_shortcut_normalization()
{
    const auto lower_l = orion::normalize_accel_string("<Control>l");
    const auto upper_l = orion::normalize_accel_string("<Control>L");
    expect_true(lower_l.has_value() && upper_l.has_value(), "Ctrl+l and Ctrl+L parse");
    expect_true(lower_l == upper_l, "Ctrl+l and Ctrl+L normalize identically");

    const auto mod_order_1 = orion::normalize_accel_string("<Control><Shift>l");
    const auto mod_order_2 = orion::normalize_accel_string("<Shift><Control>L");
    expect_true(mod_order_1.has_value() && mod_order_2.has_value(), "modifier permutations parse");
    expect_true(mod_order_1 == mod_order_2, "modifier order normalizes identically");

    const auto invalid = orion::normalize_accel_string("<NotAMod>DefinitelyNotAKey");
    expect_true(!invalid.has_value(), "invalid accelerator returns nullopt");

    const auto f6 = orion::normalize_accel_string("F6");
    const auto shift_f6 = orion::normalize_accel_string("<Shift>F6");
    expect_true(f6.has_value() && shift_f6.has_value(), "F6 and Shift+F6 parse");
    expect_true(f6 != shift_f6, "F6 and Shift+F6 remain distinct");

    const auto q1 = orion::normalize_accel_string("<Control>question");
    const auto q2 = orion::normalize_accel_string("<Control><Shift>question");
    const auto q3 = orion::normalize_accel_string("<Control><Shift>slash");
    expect_true(q1.has_value() && q2.has_value() && q3.has_value(), "shortcuts modal bindings parse");
}

void
test_no_duplicate_conflicting_bindings()
{
    std::map<orion::NormalizedAccel, std::string> capture_map;
    std::map<orion::NormalizedAccel, std::string> bubble_map;

    // Seed dynamically registered Ctrl+1..9 and Alt+1..9 capture bindings.
    for (int i = 1; i <= 9; ++i) {
        const std::string action = "win.handle-ctrl-num-" + std::to_string(i);
        const auto ctrl_n = orion::normalize_accel_string("<Control>" + std::to_string(i));
        const auto alt_n = orion::normalize_accel_string("<Alt>" + std::to_string(i));
        expect_true(ctrl_n.has_value() && alt_n.has_value(), "Ctrl/Alt+1..9 parse");
        if (ctrl_n) capture_map[*ctrl_n] = action;
        if (alt_n) capture_map[*alt_n] = action;
    }

    for (const auto& entry : orion::get_registered_accels()) {
        expect_true(!entry.action_name.empty(), "action name is non-empty");
        expect_true(
            entry.phase == GTK_PHASE_CAPTURE || entry.phase == GTK_PHASE_BUBBLE,
            "phase is either CAPTURE or BUBBLE");

        auto& phase_map = (entry.phase == GTK_PHASE_CAPTURE) ? capture_map : bubble_map;
        for (const auto& accel_str : entry.accels) {
            const auto norm = orion::normalize_accel_string(accel_str);
            if (!norm.has_value()) {
                std::fprintf(
                    stderr,
                    "FAIL: accelerator '%s' for '%s' failed to parse\n",
                    accel_str.c_str(),
                    entry.action_name.c_str());
                ++g_failures;
                continue;
            }
            const auto it = phase_map.find(*norm);
            if (it != phase_map.end() && it->second != entry.action_name) {
                std::fprintf(
                    stderr,
                    "FAIL: conflicting %s binding '%s' between '%s' and '%s'\n",
                    entry.phase == GTK_PHASE_CAPTURE ? "CAPTURE" : "BUBBLE",
                    accel_str.c_str(),
                    it->second.c_str(),
                    entry.action_name.c_str());
                ++g_failures;
            } else {
                phase_map[*norm] = entry.action_name;
            }
        }
    }
}

void
test_critical_shortcut_invariants()
{
    // win.redo must NOT be in GTK_PHASE_CAPTURE (web apps handle Ctrl+Shift+Z natively)
    const auto* redo = find_action("win.redo");
    expect_true(!redo || redo->phase != GTK_PHASE_CAPTURE, "win.redo is not in GTK_PHASE_CAPTURE");

    // Broken win.pin-tab replaced with win.pin-current-tab
    expect_true(find_action("win.pin-tab") == nullptr, "broken win.pin-tab is removed");
    const auto* pin_cur = find_action("win.pin-current-tab");
    expect_true(pin_cur != nullptr && pin_cur->phase == GTK_PHASE_CAPTURE, "win.pin-current-tab is in CAPTURE");
    expect_true(action_has_accel(pin_cur, "<Alt><Shift>p"), "win.pin-current-tab has Alt+Shift+P");

    // Dead unimplemented actions removed
    const std::vector<std::string> dead_actions = {
        "win.hide-others",
        "win.page-setup",
        "win.show-spelling-and-grammar",
        "win.check-document-now",
        "win.notes",
        "win.show-fonts",
        "win.show-design-tools",
        "win.enter-responsive-design-mode",
        "win.center",
        "win.move-left",
        "win.move-right",
        "win.move-top",
        "win.move-bottom",
    };
    for (const auto& dead : dead_actions) {
        if (find_action(dead) != nullptr) {
            std::fprintf(stderr, "FAIL: dead action '%s' is still registered\n", dead.c_str());
            ++g_failures;
        }
    }

    // Address focus & F6 region cycling
    const auto* addr = find_action("win.select-address-entry");
    expect_true(addr != nullptr && addr->phase == GTK_PHASE_CAPTURE, "win.select-address-entry in CAPTURE");
    expect_true(action_has_accel(addr, "<Control>l"), "select-address-entry has Ctrl+L");
    expect_true(action_has_accel(addr, "<Alt>d"), "select-address-entry has Alt+D");
    expect_true(!action_has_accel(addr, "F6"), "F6 freed from select-address-entry for focus cycling");

    const auto* f6_fwd = find_action("win.cycle-focus-forward");
    const auto* f6_bwd = find_action("win.cycle-focus-backward");
    expect_true(f6_fwd != nullptr && action_has_accel(f6_fwd, "F6"), "cycle-focus-forward has F6");
    expect_true(f6_bwd != nullptr && action_has_accel(f6_bwd, "<Shift>F6"), "cycle-focus-backward has Shift+F6");

    // Caret browsing & shortcuts modal
    const auto* caret = find_action("win.toggle-caret-browsing");
    expect_true(caret != nullptr && action_has_accel(caret, "F7"), "toggle-caret-browsing has F7");

    const auto* shortcuts = find_action("win.show-shortcuts");
    expect_true(shortcuts != nullptr && shortcuts->phase == GTK_PHASE_CAPTURE, "show-shortcuts in CAPTURE");
    expect_true(action_has_accel(shortcuts, "<Control>question"), "show-shortcuts has Ctrl+?");
    expect_true(action_has_accel(shortcuts, "<Control><Shift>question"), "show-shortcuts has Ctrl+Shift+?");
    expect_true(action_has_accel(shortcuts, "<Control><Shift>slash"), "show-shortcuts has Ctrl+Shift+/");

    // Standard browser muscle memory
    const auto* mute = find_action("win.mute-current-tab");
    expect_true(mute != nullptr && action_has_accel(mute, "<Control>m"), "mute-current-tab has Ctrl+M");

    const auto* dup = find_action("win.duplicate-current-tab");
    expect_true(dup != nullptr && action_has_accel(dup, "<Alt><Shift>d"), "duplicate-current-tab has Alt+Shift+D");

    const auto* priv_win = find_action("win.new-private-window");
    expect_true(action_has_accel(priv_win, "<Control><Shift>n"), "new-private-window has Ctrl+Shift+N");
    expect_true(action_has_accel(priv_win, "<Control><Shift>p"), "new-private-window has Ctrl+Shift+P");

    const auto* bmarks_all = find_action("win.add-bookmarks-for-tabs");
    expect_true(action_has_accel(bmarks_all, "<Control><Shift>d"), "add-bookmarks-for-tabs has Ctrl+Shift+D");

    const auto* downloads = find_action("win.show-downloads");
    expect_true(action_has_accel(downloads, "<Control>j"), "show-downloads has Ctrl+J");
    expect_true(action_has_accel(downloads, "<Control><Shift>y"), "show-downloads has Ctrl+Shift+Y");

    const auto* home = find_action("win.home");
    expect_true(action_has_accel(home, "<Alt>Home"), "home has Alt+Home");
    expect_true(action_has_accel(home, "<Control><Shift>h"), "home has Ctrl+Shift+H");

    const auto* zoom_out = find_action("win.zoom-out");
    expect_true(action_has_accel(zoom_out, "<Control>minus"), "zoom-out has Ctrl+-");
    expect_true(action_has_accel(zoom_out, "<Control>underscore"), "zoom-out has Ctrl+_");
    expect_true(action_has_accel(zoom_out, "<Control><Shift>minus"), "zoom-out has Ctrl+Shift+-");
    expect_true(action_has_accel(zoom_out, "<Control>KP_Subtract"), "zoom-out has Ctrl+KP_Subtract");
}

void
test_linux_non_super_alternatives()
{
    const std::vector<std::string> must_have_non_super = {
        "win.toggle-reader",
        "win.show-tab-overview",
        "win.toggle-sidebar",
        "win.go-to-previous-tab-group",
        "win.go-to-next-tab-group",
        "win.pin-current-tab",
        "win.mute-current-tab",
        "win.toggle-focus-mode",
        "win.show-picture-in-picture-video",
    };

    for (const auto& action : must_have_non_super) {
        if (!action_has_non_super_binding(action)) {
            std::fprintf(
                stderr,
                "FAIL: action '%s' lacks a Linux/Hyprland non-Super binding\n",
                action.c_str());
            ++g_failures;
        }
    }
}

void
test_tab_switcher_mru_index_adjustment()
{
    // Case 1: Single removal in the middle (index 2 removed)
    // Indices < 2 unchanged; index 2 erased; indices > 2 decremented by 1.
    {
        std::vector<uint32_t> mru = {0, 4, 2, 1, 3};
        adjust_mru_indices_on_items_changed(mru, /*position=*/2, /*removed=*/1, /*added=*/0);
        const std::vector<uint32_t> expected = {0, 3, 1, 2};
        expect_true(mru == expected, "MRU single middle removal erases target and shifts higher indices");
    }

    // Case 2: Removal at index 0 shifts every surviving index down by 1
    {
        std::vector<uint32_t> mru = {3, 1, 0, 2};
        adjust_mru_indices_on_items_changed(mru, /*position=*/0, /*removed=*/1, /*added=*/0);
        const std::vector<uint32_t> expected = {2, 0, 1};
        expect_true(mru == expected, "MRU removal at index 0 shifts all remaining indices down by 1");
    }

    // Case 3: Pure insertion (removed=0, added=2 at position 1) shifts indices >= 1 up by 2
    {
        std::vector<uint32_t> mru = {0, 2, 1, 3};
        adjust_mru_indices_on_items_changed(mru, /*position=*/1, /*removed=*/0, /*added=*/2);
        const std::vector<uint32_t> expected = {0, 4, 3, 5};
        expect_true(mru == expected, "MRU pure insertion shifts indices >= position up by added");
    }

    // Case 4: Range replacement (position=1, removed=2, added=4) erases [1,3), shifts >=3 by +2
    {
        std::vector<uint32_t> mru = {0, 1, 2, 3, 4};
        adjust_mru_indices_on_items_changed(mru, /*position=*/1, /*removed=*/2, /*added=*/4);
        const std::vector<uint32_t> expected = {0, 5, 6};
        expect_true(mru == expected, "MRU range replacement erases removed range and shifts trailing by delta");
    }

    // Case 5: Range shrink (position=1, removed=3, added=1) erases [1,4), shifts >=4 by -2
    {
        std::vector<uint32_t> mru = {5, 2, 0, 4, 1, 3};
        adjust_mru_indices_on_items_changed(mru, /*position=*/1, /*removed=*/3, /*added=*/1);
        const std::vector<uint32_t> expected = {3, 0, 2};
        expect_true(mru == expected, "MRU range shrink erases removed range and shifts trailing down");
    }

    // Case 6: Empty MRU stays empty
    {
        std::vector<uint32_t> mru;
        adjust_mru_indices_on_items_changed(mru, /*position=*/0, /*removed=*/1, /*added=*/0);
        expect_true(mru.empty(), "empty MRU stays empty");
    }
}

} // namespace

int
main()
{
    test_shortcut_normalization();
    test_no_duplicate_conflicting_bindings();
    test_critical_shortcut_invariants();
    test_linux_non_super_alternatives();
    test_tab_switcher_mru_index_adjustment();

    if (g_failures == 0) {
        std::printf("cirrus_keyboard_shortcuts_tests: ALL PASSED\n");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "cirrus_keyboard_shortcuts_tests: %d failure(s)\n", g_failures);
    return EXIT_FAILURE;
}
