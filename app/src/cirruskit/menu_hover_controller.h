#pragma once

#include <gtk/gtk.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace cirruskit {

struct MenuPoint {
    double x = 0.0;
    double y = 0.0;
    gint64 time_us = 0;
};

struct MenuRect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
};

// Pure geometric test: returns true if point `p` lies inside or on the edges of
// triangle (a, b, c).
bool point_in_triangle(MenuPoint p, MenuPoint a, MenuPoint b, MenuPoint c);

// Returns true if moving from `origin` to `cur` stays within the aiming triangle
// toward the near vertical edge of `submenu_rect` (padded vertically by
// `vertical_pad_px`) and progresses horizontally toward the submenu.
bool is_aiming_toward_submenu(
    MenuPoint origin,
    MenuPoint cur,
    const MenuRect& submenu_rect,
    bool submenu_on_right,
    double vertical_pad_px = 10.0);

// Tracks a short rolling pointer trail to smooth out 1-2px input jitter while
// keeping vertical / reverse-direction exits instantaneous.
class SafeTriangleTracker {
public:
    static constexpr std::size_t kMaxTrail = 8;
    static constexpr gint64 kTrailWindowUs = 140000; // 140 ms rolling origin window
    static constexpr double kRetreatTolerancePx = 4.0;
    static constexpr double kPureVerticalEscapePx = 22.0;

    void reset();
    void anchor_at(MenuPoint pt, bool submenu_on_right);
    void record_sample(MenuPoint pt);

    // Evaluates whether `cur` should keep the submenu locked open (safe triangle active).
    bool should_hold_submenu(
        MenuPoint cur,
        const MenuRect& submenu_rect,
        bool submenu_on_right,
        double vertical_pad_px = 10.0);

private:
    MenuPoint pick_origin(MenuPoint cur) const;

    std::array<MenuPoint, kMaxTrail> m_trail{};
    std::size_t m_count = 0;
    std::size_t m_head = 0;
    bool m_has_anchor = false;
    bool m_submenu_on_right = true;
    double m_best_toward_x = 0.0;
    double m_last_progress_y = 0.0;
};

// Installs global GTK4 emission hooks that:
//  1. Upgrade sliding GtkPopoverMenus (including Libadwaita tab context menus and
//     WebKitGTK page context menus) to GTK_POPOVER_MENU_NESTED so submenus open on hover.
//  2. Replace GtkModelButton's fixed 80ms hover timeout with instant hover-open and a
//     geometric safe-triangle aiming zone (handling both right-opened and left-flipped
//     submenus across arbitrary nesting depths).
void install_menu_hover_controller();

// Like gtk_popover_menu_add_child(), but also searches nested submenu GtkPopoverMenus
// recursively when GTK_POPOVER_MENU_NESTED is active.
gboolean popover_menu_add_child_recursive(
    GtkPopoverMenu* menu,
    GtkWidget* child,
    const char* id);

} // namespace cirruskit
