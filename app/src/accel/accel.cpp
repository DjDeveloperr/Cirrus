#include "accel.h"

#ifndef CIRRUS_ACCEL_UNIT_TEST
#include "app.h"
#endif

namespace orion {

// See also: gdk/gdkkeysyms.h
// Every action listed here must exist in app/src/action/main_window/action_map.cpp
// and take no activation parameter (stateless ACTION or STATEFUL_ACTION).
static const std::vector<ActionAccel> action_accels
{
	// Main Menu: Orion
	{ "win.settings", {"<Control>comma"} },
	{ "win.settings-for-current-page", {"<Control><Alt>comma"} },
	{ "win.reset-orion", {"<Control><Shift>BackSpace"} },
	// Freed <Control>h for Chrome-standard History (win.show-history)
	{ "win.hide-orion", {} },
	{ "win.quit-orion", {"<Control>q"}, GTK_PHASE_CAPTURE },

	// Main Menu: File
	// Ctrl+T opens a new tab directly and focuses the address bar; Ctrl+K opens the command bar.
	{ "win.new-tab", {"<Control>t"}, GTK_PHASE_CAPTURE },
	{ "win.command-bar", {"<Control>k"}, GTK_PHASE_CAPTURE },
	{ "win.command-bar-tabs", {"<Control><Shift>a"}, GTK_PHASE_CAPTURE },
	{ "win.new-window", {"<Control>n"}, GTK_PHASE_CAPTURE },
	{ "win.new-focus-window", {"<Control><Shift>u"}, GTK_PHASE_CAPTURE },
	{ "win.new-private-window", {"<Control><Shift>n", "<Control><Shift>p"}, GTK_PHASE_CAPTURE },
	{ "win.open-file", {"<Control>o"} },
	{ "win.edit-current-window-group", {"<Control><Shift>s"} },
	{ "win.close-current-window", {"<Control><Shift>w"}, GTK_PHASE_CAPTURE },
	{ "win.close-all-windows", {"<Control><Alt><Shift>w"}, GTK_PHASE_CAPTURE },
	{ "win.close-current-tab", {"<Control>w", "<Control>F4"}, GTK_PHASE_CAPTURE },
	{ "win.save-page", {"<Control>s"} },
	{ "win.print", {"<Control>p"} },

	// Main Menu: Edit
	// Keep redo in BUBBLE phase so web apps (Figma, Docs, Notion, GitHub, Monaco) handle Ctrl+Shift+Z natively.
	{ "win.redo", {"<Control><Shift>z"}, GTK_PHASE_BUBBLE },
	{ "win.copy-page-url", {"<Control><Shift>c"} },
	{ "win.copy-url-as-markdown", {"<Control><Alt><Shift>c"} },
	{ "win.paste-and-match-style", {"<Control><Alt><Shift>v"} },
	{ "win.find", {"<Control>f"}, GTK_PHASE_CAPTURE },
	{ "win.find-next", {"F3", "<Control>g"}, GTK_PHASE_CAPTURE },
	{ "win.find-previous", {"<Shift>F3", "<Control><Shift>g"}, GTK_PHASE_CAPTURE },
	{ "win.use-selection-for-find", {"<Control>e"} },
	// Freed <Control>j for Chrome-standard Downloads (win.show-downloads)
	{ "win.jump-to-selection", {} },

	// Main Menu: View
	{ "win.bookmarks-bar-visibility", {"<Control><Shift>b"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-sidebar", {"<Control><Shift>l", "<Control><Alt>s"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-windows-sidebar", {"<Control><Alt>1"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-vertical-tabs-sidebar", {"<Control><Alt>2"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-bookmarks-sidebar", {"<Control><Alt>3"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-reading-list-sidebar", {"<Control><Alt>4"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-reader", {"F9", "<Alt><Shift>r", "<Shift><Super>r"}, GTK_PHASE_CAPTURE },
	{ "win.show-tab-overview", {"<Control><Shift>space", "<Alt><Shift>t", "<Control><Super>t"}, GTK_PHASE_CAPTURE },
	{ "win.show-downloads", {"<Control>j", "<Control><Shift>y"}, GTK_PHASE_CAPTURE },
	{ "win.task-manager", {"<Shift>Escape"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-focus-mode", {"<Control><Alt>f", "<Shift><Super>f"}, GTK_PHASE_CAPTURE },
	{ "win.stop", {"Escape"} },
	{ "win.reload-this-page", {"<Control>r", "F5"}, GTK_PHASE_CAPTURE },
	{ "win.reload-current-page-bypass-cache", {"<Control><Shift>r", "<Control>F5"}, GTK_PHASE_CAPTURE },
	{ "win.reload-all-tabs-in-window", {"<Control><Alt>r"}, GTK_PHASE_CAPTURE },
	{ "win.show-picture-in-picture-video", {"<Alt><Shift>v", "<Shift><Super>p"}, GTK_PHASE_CAPTURE },
	{ "win.reset-zoom", {"<Control>0", "<Control>KP_0"}, GTK_PHASE_CAPTURE },
	{ "win.zoom-in", {"<Control>equal", "<Control>plus", "<Control><Shift>plus", "<Control>KP_Add"}, GTK_PHASE_CAPTURE },
	{ "win.zoom-out", {"<Control>minus", "<Control>underscore", "<Control><Shift>minus", "<Control><Shift>underscore", "<Control>KP_Subtract"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-full-screen", {"F11"}, GTK_PHASE_CAPTURE },
	{ "win.toggle-caret-browsing", {"F7"}, GTK_PHASE_CAPTURE },

	// Main Menu: History
	{ "win.show-history", {"<Control>h"}, GTK_PHASE_CAPTURE },
	{ "win.back", {"<Alt>Left", "Back", "<Control>bracketleft"}, GTK_PHASE_CAPTURE },
	{ "win.forward", {"<Alt>Right", "Forward", "<Control>bracketright"}, GTK_PHASE_CAPTURE },
	{ "win.home", {"<Alt>Home", "<Control><Shift>h"}, GTK_PHASE_CAPTURE },
	{ "win.reopen-last-closed-tab", {"<Control><Shift>t"}, GTK_PHASE_CAPTURE },

	// Main Menu: Bookmarks
	{ "win.show-bookmarks", {"<Control><Shift>o"}, GTK_PHASE_CAPTURE },
	{ "win.show-reading-list", {"<Alt><Shift>b"}, GTK_PHASE_CAPTURE },
	{ "win.add-bookmark", {"<Control>d"}, GTK_PHASE_CAPTURE },
	{ "win.add-bookmarks-for-tabs", {"<Control><Shift>d"}, GTK_PHASE_CAPTURE },

	// Main Menu: Tools
	// Moved off <Control><Shift>o so Chrome-standard Bookmarks Manager owns <Control><Shift>o
	{ "win.passwords", {"<Control><Alt><Shift>o"}, GTK_PHASE_CAPTURE },
	{ "win.enable-compatibility-mode", {"<Control><Shift>e"}, GTK_PHASE_CAPTURE },

	// Main Menu: Develop
	{ "win.toggle-web-inspector", {"F12", "<Control><Shift>i", "<Control><Shift>j"}, GTK_PHASE_CAPTURE },
	{ "win.open-console", {"<Alt><Super>c"}, GTK_PHASE_CAPTURE },
	{ "win.open-network", {"<Alt><Super>n"}, GTK_PHASE_CAPTURE },
	{ "win.open-storage", {"<Alt><Super>o"}, GTK_PHASE_CAPTURE },
	{ "win.open-resources", {"<Alt><Super>a"}, GTK_PHASE_CAPTURE },
	{ "win.open-graphics", {"<Alt><Super>g"}, GTK_PHASE_CAPTURE },
	{ "win.start-performance-profile", {"<Alt><Super>p"}, GTK_PHASE_CAPTURE },
	{ "win.edit-cookies", {"<Control><Super>c"}, GTK_PHASE_CAPTURE },
	{ "win.empty-cache", {"<Alt><Super>e"}, GTK_PHASE_CAPTURE },
	{ "win.view-source", {"<Control>u", "<Alt><Super>u"}, GTK_PHASE_CAPTURE },

	// Main Menu: Window & Tabs
	{ "win.minimize", {"<Super>m"}, GTK_PHASE_CAPTURE },
	{ "win.fill", {} },
	{ "win.show-previous-tab-accelerator", {"<Control><Shift>Tab", "<Control><Shift>ISO_Left_Tab", "<Control>ISO_Left_Tab"}, GTK_PHASE_CAPTURE },
	{ "win.show-next-tab-accelerator", {"<Control>Tab"}, GTK_PHASE_CAPTURE },
	{ "win.show-previous-tab", {"<Control>Page_Up"}, GTK_PHASE_CAPTURE },
	{ "win.show-next-tab", {"<Control>Page_Down"}, GTK_PHASE_CAPTURE },
	{ "win.go-to-previous-tab-group", {"<Control><Alt>Up", "<Control><Alt>Page_Up", "<Shift><Super>Up"}, GTK_PHASE_CAPTURE },
	{ "win.go-to-next-tab-group", {"<Control><Alt>Down", "<Control><Alt>Page_Down", "<Shift><Super>Down"}, GTK_PHASE_CAPTURE },
	{ "win.mute-current-tab", {"<Control>m"}, GTK_PHASE_CAPTURE },
	{ "win.duplicate-current-tab", {"<Alt><Shift>d"}, GTK_PHASE_CAPTURE },
	{ "win.pin-current-tab", {"<Alt><Shift>p", "<Shift><Super>i"}, GTK_PHASE_CAPTURE },
	{ "win.suspend-current-tab", {"<Control><Shift><Super>s"}, GTK_PHASE_CAPTURE },

	// Navigation, Focus Cycling & Shortcuts Help
	{ "win.select-address-entry", {"<Control>l", "<Alt>d"}, GTK_PHASE_CAPTURE },
	{ "win.cycle-focus-forward", {"F6"}, GTK_PHASE_CAPTURE },
	{ "win.cycle-focus-backward", {"<Shift>F6"}, GTK_PHASE_CAPTURE },
	{ "win.show-shortcuts", {"<Control>question", "<Control><Shift>question", "<Control><Shift>slash"}, GTK_PHASE_CAPTURE },
#ifndef NDEBUG
	{ "win.test-action", {"<Control><Alt><Shift>t"}, GTK_PHASE_CAPTURE }, // exists to wire up to whatever code you may need for testing
#endif
};

std::optional<NormalizedAccel>
normalize_accel_string(const std::string& accel)
{
    guint keyval = 0;
    GdkModifierType mods = GDK_NO_MODIFIER_MASK;
    if (!gtk_accelerator_parse(accel.c_str(), &keyval, &mods)) {
        return std::nullopt;
    }
    return NormalizedAccel{
        .keyval = gdk_keyval_to_lower(keyval),
        .mods = GdkModifierType(gtk_accelerator_get_default_mod_mask() & mods),
    };
}

const std::vector<ActionAccel>&
get_registered_accels()
{
    return action_accels;
}

#ifndef CIRRUS_ACCEL_UNIT_TEST

static void
set_accel_for_action(OrionApp* app, const char* action_name, const std::vector<std::string>& accels, GtkPropagationPhase phase)
{
    orion_app_set_accels_for_action(ORION_APP(app), action_name, accels, phase);
}

void
register_accels(OrionApp* app)
{
	for (const auto& action_accel : action_accels) {
        set_accel_for_action(app, action_accel.action_name.c_str(), action_accel.accels, action_accel.phase);
	}
}

void
undo_tab_close_accel_set_enabled(OrionApp* app, bool is_enabled)
{
    std::vector<std::string> accels{};
    if (is_enabled) {
        accels.push_back("<Control>z");
    }
    set_accel_for_action(app, "win.undo-tab-close", accels, GTK_PHASE_BUBBLE);
}

void
register_ctrl_num_accels(OrionApp* app)
{
    for (int i = 1; i <= 9; i++) {
        std::string action_name = "win.handle-ctrl-num-" + std::to_string(i);
        std::string ctrl_accel = "<Control>" + std::to_string(i);
        std::string alt_accel = "<Alt>" + std::to_string(i);
        set_accel_for_action(
            app,
            action_name.c_str(),
            std::vector<std::string>{ctrl_accel, alt_accel},
            GTK_PHASE_CAPTURE);
    }
}

#endif // CIRRUS_ACCEL_UNIT_TEST

} // namespace orion
