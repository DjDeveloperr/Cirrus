#include "menu_hover_controller.h"

#include <algorithm>
#include <cmath>

namespace cirruskit {

namespace {

constexpr guint kTriangleStallReleaseMs = 260;
constexpr double kTriangleVerticalPadPx = 12.0;

constexpr const char* kMenuStateKey = "cirrus-menu-hover-state";
constexpr const char* kMotionStrippedKey = "cirrus-model-button-motion-stripped";
constexpr const char* kKeepSlidingKey = "cirrus-keep-sliding";
constexpr const char* kSubmenuOpenCssClass = "cirrus-submenu-open";
constexpr const char* kTriangleLockCssClass = "cirrus-triangle-lock";

double cross2d(MenuPoint a, MenuPoint b, MenuPoint c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

GType model_button_gtype()
{
    static GType s_type = G_TYPE_INVALID;
    if (G_UNLIKELY(s_type == G_TYPE_INVALID)) {
        s_type = g_type_from_name("GtkModelButton");
    }
    return s_type;
}

bool is_model_button(GtkWidget* widget)
{
    if (!widget) return false;
    const GType mb_type = model_button_gtype();
    return mb_type != G_TYPE_INVALID && G_OBJECT_TYPE(widget) == mb_type;
}

GtkWidget* find_model_button_ancestor(GtkWidget* widget, GtkWidget* stop_at)
{
    for (GtkWidget* w = widget; w != nullptr && w != stop_at; w = gtk_widget_get_parent(w)) {
        if (is_model_button(w)) {
            return w;
        }
    }
    return nullptr;
}

// Returns a new reference (caller must g_object_unref) or nullptr.
GtkPopoverMenu* get_model_button_submenu(GtkWidget* model_button)
{
    if (!is_model_button(model_button)) return nullptr;
    GtkWidget* pop = nullptr;
    g_object_get(model_button, "popover", &pop, nullptr);
    if (!pop) return nullptr;
    if (GTK_IS_POPOVER_MENU(pop)) {
        return GTK_POPOVER_MENU(pop);
    }
    g_object_unref(pop);
    return nullptr;
}

void strip_model_button_motion_controller(GtkWidget* button)
{
    if (!is_model_button(button)) return;
    if (g_object_get_data(G_OBJECT(button), kMotionStrippedKey) != nullptr) return;

    GListModel* controllers = gtk_widget_observe_controllers(button);
    if (!controllers) return;

    const guint n = g_list_model_get_n_items(controllers);
    for (guint i = n; i > 0; --i) {
        GObject* item = G_OBJECT(g_list_model_get_item(controllers, i - 1));
        if (!item) continue;
        if (GTK_IS_EVENT_CONTROLLER_MOTION(item)) {
            gtk_widget_remove_controller(button, GTK_EVENT_CONTROLLER(item));
        }
        g_object_unref(item);
    }
    g_object_unref(controllers);

    g_object_set_data(G_OBJECT(button), kMotionStrippedKey, GINT_TO_POINTER(1));
}

void strip_descendant_model_buttons(GtkWidget* root)
{
    if (!root) return;
    if (is_model_button(root)) {
        strip_model_button_motion_controller(root);
        // Do not descend into child GtkPopoverMenu submenus here; they manage
        // themselves when they map.
        return;
    }
    for (GtkWidget* child = gtk_widget_get_first_child(root);
         child != nullptr;
         child = gtk_widget_get_next_sibling(child))
    {
        if (GTK_IS_POPOVER(child) && child != root) {
            continue;
        }
        strip_descendant_model_buttons(child);
    }
}

// Sums GdkPopup offsets from `surface` up to its root toplevel GdkSurface.
GdkSurface* surface_root_offset(GdkSurface* surface, double* out_x, double* out_y)
{
    double x = 0.0;
    double y = 0.0;
    GdkSurface* cur = surface;
    int depth = 0;
    while (cur && GDK_IS_POPUP(cur) && depth < 16) {
        GdkPopup* popup = GDK_POPUP(cur);
        x += static_cast<double>(gdk_popup_get_position_x(popup));
        y += static_cast<double>(gdk_popup_get_position_y(popup));
        cur = gdk_popup_get_parent(popup);
        ++depth;
    }
    *out_x = x;
    *out_y = y;
    return cur;
}

// Computes the submenu's visual bounding box in `parent_menu`'s widget coordinates.
bool compute_submenu_rect_in_parent(
    GtkPopoverMenu* parent_menu,
    GtkWidget* opener_button,
    GtkPopoverMenu* submenu,
    MenuRect* out_rect,
    bool* out_on_right)
{
    const double parent_w = static_cast<double>(gtk_widget_get_width(GTK_WIDGET(parent_menu)));
    if (parent_w <= 1.0) return false;

    double sub_w = static_cast<double>(gtk_widget_get_width(GTK_WIDGET(submenu)));
    double sub_h = static_cast<double>(gtk_widget_get_height(GTK_WIDGET(submenu)));
    if (sub_w <= 1.0 || sub_h <= 1.0) {
        int min_w = 0, nat_w = 0, min_h = 0, nat_h = 0;
        gtk_widget_measure(GTK_WIDGET(submenu), GTK_ORIENTATION_HORIZONTAL, -1, &min_w, &nat_w, nullptr, nullptr);
        gtk_widget_measure(GTK_WIDGET(submenu), GTK_ORIENTATION_VERTICAL, -1, &min_h, &nat_h, nullptr, nullptr);
        sub_w = std::max(sub_w, static_cast<double>(std::max(nat_w, 160)));
        sub_h = std::max(sub_h, static_cast<double>(std::max(nat_h, 80)));
    }

    GtkNative* parent_native = GTK_NATIVE(parent_menu);
    GtkNative* sub_native = GTK_NATIVE(submenu);
    GdkSurface* parent_surf = parent_native ? gtk_native_get_surface(parent_native) : nullptr;
    GdkSurface* sub_surf = sub_native ? gtk_native_get_surface(sub_native) : nullptr;

    if (parent_surf && sub_surf) {
        double p_root_x = 0.0, p_root_y = 0.0;
        double s_root_x = 0.0, s_root_y = 0.0;
        GdkSurface* p_top = surface_root_offset(parent_surf, &p_root_x, &p_root_y);
        GdkSurface* s_top = surface_root_offset(sub_surf, &s_root_x, &s_root_y);

        if (p_top && p_top == s_top) {
            double p_tx = 0.0, p_ty = 0.0;
            double s_tx = 0.0, s_ty = 0.0;
            gtk_native_get_surface_transform(parent_native, &p_tx, &p_ty);
            gtk_native_get_surface_transform(sub_native, &s_tx, &s_ty);

            const double rel_x = (s_root_x + s_tx) - (p_root_x + p_tx);
            const double rel_y = (s_root_y + s_ty) - (p_root_y + p_ty);

            // Guard against unconfigured (0,0) popup coordinates right before first frame.
            const bool looks_positioned =
                (std::abs(s_root_x - p_root_x) > 1.0) || (std::abs(s_root_y - p_root_y) > 1.0);
            if (looks_positioned) {
                out_rect->x = rel_x;
                out_rect->y = rel_y;
                out_rect->w = sub_w;
                out_rect->h = sub_h;
                *out_on_right = (rel_x + sub_w * 0.5) >= (parent_w * 0.5);
                return true;
            }
        }
    }

    // Fallback before the compositor configures the popup surface on frame 0:
    // assume standard right-aligned cascade anchored at the opener row.
    graphene_rect_t btn_bounds{};
    double btn_y = 0.0;
    if (opener_button &&
        gtk_widget_compute_bounds(opener_button, GTK_WIDGET(parent_menu), &btn_bounds))
    {
        btn_y = static_cast<double>(btn_bounds.origin.y);
    }

    const bool rtl = (gtk_widget_get_direction(GTK_WIDGET(parent_menu)) == GTK_TEXT_DIR_RTL);
    *out_on_right = !rtl;
    out_rect->x = rtl ? -sub_w : parent_w;
    out_rect->y = btn_y;
    out_rect->w = sub_w;
    out_rect->h = sub_h;
    return true;
}

struct MenuHoverState {
    GtkPopoverMenu* menu = nullptr; // owner (guaranteed alive while state is attached)
    GWeakRef open_button_ref;
    GWeakRef open_submenu_ref;
    GWeakRef pending_button_ref;
    SafeTriangleTracker triangle;
    guint stall_timer_id = 0;
    bool triangle_locked = false;
    bool has_pointer_pos = false;
    MenuPoint last_pointer{};

    explicit MenuHoverState(GtkPopoverMenu* m)
        : menu(m)
    {
        g_weak_ref_init(&open_button_ref, nullptr);
        g_weak_ref_init(&open_submenu_ref, nullptr);
        g_weak_ref_init(&pending_button_ref, nullptr);
    }

    ~MenuHoverState()
    {
        cancel_stall_timer();
        clear_visual_states();
        g_weak_ref_clear(&open_button_ref);
        g_weak_ref_clear(&open_submenu_ref);
        g_weak_ref_clear(&pending_button_ref);
    }

    void cancel_stall_timer()
    {
        if (stall_timer_id != 0) {
            g_source_remove(stall_timer_id);
            stall_timer_id = 0;
        }
    }

    void set_triangle_lock(bool locked)
    {
        if (triangle_locked == locked) return;
        triangle_locked = locked;
        if (!menu) return;
        if (locked) {
            gtk_widget_add_css_class(GTK_WIDGET(menu), kTriangleLockCssClass);
        } else {
            gtk_widget_remove_css_class(GTK_WIDGET(menu), kTriangleLockCssClass);
        }
    }

    void clear_visual_states()
    {
        set_triangle_lock(false);
        if (GtkWidget* btn = GTK_WIDGET(g_weak_ref_get(&open_button_ref))) {
            gtk_widget_remove_css_class(btn, kSubmenuOpenCssClass);
            g_object_unref(btn);
        }
    }
};

MenuHoverState* get_menu_state(GtkPopoverMenu* menu)
{
    if (!menu) return nullptr;
    return static_cast<MenuHoverState*>(g_object_get_data(G_OBJECT(menu), kMenuStateKey));
}

GtkPopoverMenu* get_parent_popover_menu(GtkPopoverMenu* submenu)
{
    if (!submenu) return nullptr;
    GtkWidget* parent = gtk_widget_get_parent(GTK_WIDGET(submenu));
    if (!parent) return nullptr;
    GtkWidget* ancestor = gtk_widget_get_ancestor(parent, GTK_TYPE_POPOVER_MENU);
    return ancestor ? GTK_POPOVER_MENU(ancestor) : nullptr;
}

void close_open_submenu_tree(MenuHoverState* state)
{
    if (!state) return;
    state->cancel_stall_timer();
    state->set_triangle_lock(false);
    state->triangle.reset();
    g_weak_ref_set(&state->pending_button_ref, nullptr);

    if (GtkWidget* open_btn = GTK_WIDGET(g_weak_ref_get(&state->open_button_ref))) {
        gtk_widget_remove_css_class(open_btn, kSubmenuOpenCssClass);
        g_object_unref(open_btn);
    }
    g_weak_ref_set(&state->open_button_ref, nullptr);

    if (GtkPopoverMenu* sub = GTK_POPOVER_MENU(g_weak_ref_get(&state->open_submenu_ref))) {
        g_weak_ref_set(&state->open_submenu_ref, nullptr);
        if (MenuHoverState* sub_state = get_menu_state(sub)) {
            close_open_submenu_tree(sub_state);
        }
        if (gtk_widget_get_visible(GTK_WIDGET(sub))) {
            gtk_popover_popdown(GTK_POPOVER(sub));
        }
        g_object_unref(sub);
    }
}

void on_child_submenu_hidden(GtkWidget* sub_widget, gpointer user_data)
{
    auto* parent_menu = GTK_POPOVER_MENU(user_data);
    MenuHoverState* parent_state = get_menu_state(parent_menu);
    if (!parent_state) return;

    GtkPopoverMenu* tracked = GTK_POPOVER_MENU(g_weak_ref_get(&parent_state->open_submenu_ref));
    if (tracked == GTK_POPOVER_MENU(sub_widget)) {
        parent_state->cancel_stall_timer();
        parent_state->set_triangle_lock(false);
        parent_state->triangle.reset();
        g_weak_ref_set(&parent_state->pending_button_ref, nullptr);
        if (GtkWidget* btn = GTK_WIDGET(g_weak_ref_get(&parent_state->open_button_ref))) {
            gtk_widget_remove_css_class(btn, kSubmenuOpenCssClass);
            g_object_unref(btn);
        }
        g_weak_ref_set(&parent_state->open_button_ref, nullptr);
        g_weak_ref_set(&parent_state->open_submenu_ref, nullptr);
    }
    if (tracked) {
        g_object_unref(tracked);
    }
}

void open_submenu_for_button(MenuHoverState* state, GtkWidget* button, GtkPopoverMenu* submenu, MenuPoint cur_pt)
{
    if (!state || !button || !submenu) return;

    GtkPopoverMenu* current_sub = GTK_POPOVER_MENU(g_weak_ref_get(&state->open_submenu_ref));
    const bool already_open = (current_sub == submenu) && gtk_widget_get_visible(GTK_WIDGET(submenu));
    if (current_sub) {
        g_object_unref(current_sub);
    }

    if (already_open) {
        state->cancel_stall_timer();
        state->set_triangle_lock(false);
        g_weak_ref_set(&state->pending_button_ref, nullptr);
        MenuRect sub_rect{};
        bool on_right = true;
        if (compute_submenu_rect_in_parent(state->menu, button, submenu, &sub_rect, &on_right)) {
            state->triangle.anchor_at(cur_pt, on_right);
        }
        return;
    }

    close_open_submenu_tree(state);

    g_weak_ref_set(&state->open_button_ref, button);
    g_weak_ref_set(&state->open_submenu_ref, submenu);
    gtk_widget_add_css_class(button, kSubmenuOpenCssClass);

    // Connect once per submenu->parent pair so keyboard Left / Escape / action activation
    // clears our highlight and lock cleanly.
    constexpr const char* kHideHookedKey = "cirrus-submenu-hide-hooked";
    if (g_object_get_data(G_OBJECT(submenu), kHideHookedKey) == nullptr) {
        g_object_set_data(G_OBJECT(submenu), kHideHookedKey, GINT_TO_POINTER(1));
        g_signal_connect_object(
            submenu, "hide", G_CALLBACK(on_child_submenu_hidden), state->menu, G_CONNECT_DEFAULT);
    }

    // Trigger GtkModelButton's native submenu open path so GTK's internal open_submenu,
    // parent_menu, focus, and accessibility state stay 100% consistent with keyboard nav.
    if (!gtk_widget_get_visible(GTK_WIDGET(submenu))) {
        g_signal_emit_by_name(button, "clicked");
    }

    MenuRect sub_rect{};
    bool on_right = true;
    if (compute_submenu_rect_in_parent(state->menu, button, submenu, &sub_rect, &on_right)) {
        state->triangle.anchor_at(cur_pt, on_right);
    } else {
        state->triangle.anchor_at(cur_pt, true);
    }
}

void activate_hovered_item_now(MenuHoverState* state, GtkWidget* hovered_btn, MenuPoint cur_pt)
{
    if (!state) return;
    state->cancel_stall_timer();
    state->set_triangle_lock(false);
    g_weak_ref_set(&state->pending_button_ref, nullptr);

    if (!hovered_btn || !gtk_widget_get_sensitive(hovered_btn)) {
        return;
    }

    GtkPopoverMenu* sub = get_model_button_submenu(hovered_btn);
    if (sub) {
        open_submenu_for_button(state, hovered_btn, sub, cur_pt);
        g_object_unref(sub);
        return;
    }

    // Regular non-submenu item: close any open submenu and focus the hovered item.
    close_open_submenu_tree(state);
    if (gtk_widget_get_focusable(hovered_btn) && !gtk_widget_has_focus(hovered_btn)) {
        gtk_widget_grab_focus(hovered_btn);
    }
}

gboolean on_triangle_stall_timeout(gpointer user_data)
{
    auto* state = static_cast<MenuHoverState*>(user_data);
    state->stall_timer_id = 0;

    GtkWidget* pending_btn = GTK_WIDGET(g_weak_ref_get(&state->pending_button_ref));
    g_weak_ref_set(&state->pending_button_ref, nullptr);

    if (pending_btn) {
        activate_hovered_item_now(state, pending_btn, state->last_pointer);
        g_object_unref(pending_btn);
    } else {
        state->set_triangle_lock(false);
    }
    return G_SOURCE_REMOVE;
}

void notify_ancestor_menus_child_entered(GtkPopoverMenu* submenu)
{
    GtkPopoverMenu* cur = get_parent_popover_menu(submenu);
    int depth = 0;
    while (cur && depth < 16) {
        if (MenuHoverState* parent_state = get_menu_state(cur)) {
            parent_state->cancel_stall_timer();
            parent_state->set_triangle_lock(false);
            g_weak_ref_set(&parent_state->pending_button_ref, nullptr);
        }
        cur = get_parent_popover_menu(cur);
        ++depth;
    }
}

void handle_menu_pointer_motion(MenuHoverState* state, double x, double y, bool is_enter)
{
    if (!state || !state->menu) return;
    if (!gtk_widget_get_visible(GTK_WIDGET(state->menu))) return;

    notify_ancestor_menus_child_entered(state->menu);

    const MenuPoint cur_pt{x, y, g_get_monotonic_time()};
    state->has_pointer_pos = true;
    state->last_pointer = cur_pt;

    GtkWidget* picked = gtk_widget_pick(GTK_WIDGET(state->menu), x, y, GTK_PICK_DEFAULT);
    GtkWidget* hovered_btn = find_model_button_ancestor(picked, GTK_WIDGET(state->menu));
    if (hovered_btn) {
        strip_model_button_motion_controller(hovered_btn);
    }

    GtkWidget* open_btn = GTK_WIDGET(g_weak_ref_get(&state->open_button_ref));
    GtkPopoverMenu* open_sub = GTK_POPOVER_MENU(g_weak_ref_get(&state->open_submenu_ref));
    const bool has_open_sub = (open_btn != nullptr && open_sub != nullptr &&
                               gtk_widget_get_visible(GTK_WIDGET(open_sub)));

    // If the user just re-entered this parent menu from its open child submenu (or elsewhere)
    // onto a DIFFERENT item, reset the old safe-triangle history so switching items is instant.
    if (is_enter && has_open_sub && hovered_btn != open_btn) {
        state->triangle.reset();
        if (hovered_btn) {
            activate_hovered_item_now(state, hovered_btn, cur_pt);
        }
        g_clear_object(&open_btn);
        g_clear_object(&open_sub);
        return;
    }

    if (has_open_sub) {
        MenuRect sub_rect{};
        bool on_right = true;
        const bool have_rect =
            compute_submenu_rect_in_parent(state->menu, open_btn, open_sub, &sub_rect, &on_right);

        if (hovered_btn == open_btn) {
            // Pointer is on the active submenu's opener row: keep anchor tracking the exit point.
            state->cancel_stall_timer();
            state->set_triangle_lock(false);
            g_weak_ref_set(&state->pending_button_ref, nullptr);
            state->triangle.anchor_at(cur_pt, on_right);
        } else if (have_rect &&
                   state->triangle.should_hold_submenu(cur_pt, sub_rect, on_right, kTriangleVerticalPadPx))
        {
            // Pointer is gliding diagonally inside the safe triangle toward the open submenu!
            state->set_triangle_lock(true);
            g_weak_ref_set(&state->pending_button_ref, hovered_btn);
            state->cancel_stall_timer();
            state->stall_timer_id = g_timeout_add(
                kTriangleStallReleaseMs, on_triangle_stall_timeout, state);
        } else {
            // Pointer left the safe triangle (e.g. moved straight down or away from submenu).
            if (hovered_btn) {
                activate_hovered_item_now(state, hovered_btn, cur_pt);
            } else {
                // Over separator/padding outside triangle: keep tracking trail without premature close.
                state->triangle.record_sample(cur_pt);
            }
        }
    } else {
        state->triangle.record_sample(cur_pt);
        if (hovered_btn) {
            activate_hovered_item_now(state, hovered_btn, cur_pt);
        }
    }

    g_clear_object(&open_btn);
    g_clear_object(&open_sub);
}

void on_menu_motion_enter(
    GtkEventControllerMotion* /*ctrl*/, double x, double y, gpointer user_data)
{
    handle_menu_pointer_motion(static_cast<MenuHoverState*>(user_data), x, y, true);
}

void on_menu_motion(
    GtkEventControllerMotion* /*ctrl*/, double x, double y, gpointer user_data)
{
    handle_menu_pointer_motion(static_cast<MenuHoverState*>(user_data), x, y, false);
}

void on_menu_motion_leave(GtkEventControllerMotion* /*ctrl*/, gpointer user_data)
{
    auto* state = static_cast<MenuHoverState*>(user_data);
    if (!state) return;
    // Do NOT close the open submenu on leave: the user is likely crossing the gap into it!
    // Clear triangle-lock visual suppression so hover styles stay crisp if they re-enter.
    state->set_triangle_lock(false);
}

void on_menu_closed_or_hidden(GtkWidget* widget, gpointer /*user_data*/)
{
    if (!GTK_IS_POPOVER_MENU(widget)) return;
    if (MenuHoverState* state = get_menu_state(GTK_POPOVER_MENU(widget))) {
        close_open_submenu_tree(state);
    }
}

void on_menu_model_notify(GObject* obj, GParamSpec* /*pspec*/, gpointer /*user_data*/)
{
    if (!GTK_IS_POPOVER_MENU(obj)) return;
    GtkPopoverMenu* menu = GTK_POPOVER_MENU(obj);
    if (MenuHoverState* state = get_menu_state(menu)) {
        close_open_submenu_tree(state);
    }
    if (gtk_popover_menu_get_flags(menu) & GTK_POPOVER_MENU_NESTED) {
        strip_descendant_model_buttons(GTK_WIDGET(menu));
    }
}

void attach_menu_hover_controller(GtkPopoverMenu* menu)
{
    if (!menu) return;
    if (get_menu_state(menu) != nullptr) return;

    auto* state = new MenuHoverState(menu);
    g_object_set_data_full(
        G_OBJECT(menu),
        kMenuStateKey,
        state,
        [](gpointer ptr) { delete static_cast<MenuHoverState*>(ptr); });

    GtkEventController* motion = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(motion, GTK_PHASE_CAPTURE);
    g_signal_connect(motion, "enter", G_CALLBACK(on_menu_motion_enter), state);
    g_signal_connect(motion, "motion", G_CALLBACK(on_menu_motion), state);
    g_signal_connect(motion, "leave", G_CALLBACK(on_menu_motion_leave), state);
    gtk_widget_add_controller(GTK_WIDGET(menu), motion);

    g_signal_connect(menu, "hide", G_CALLBACK(on_menu_closed_or_hidden), nullptr);
    g_signal_connect(menu, "closed", G_CALLBACK(on_menu_closed_or_hidden), nullptr);
    g_signal_connect(menu, "notify::menu-model", G_CALLBACK(on_menu_model_notify), nullptr);
}

gboolean on_model_button_map_hook(
    GSignalInvocationHint* /*ihint*/,
    guint /*n_param_values*/,
    const GValue* param_values,
    gpointer /*data*/)
{
    GtkWidget* widget = GTK_WIDGET(g_value_get_object(&param_values[0]));
    if (!widget || !is_model_button(widget)) return TRUE;

    GtkWidget* menu = gtk_widget_get_ancestor(widget, GTK_TYPE_POPOVER_MENU);
    if (menu && (gtk_popover_menu_get_flags(GTK_POPOVER_MENU(menu)) & GTK_POPOVER_MENU_NESTED)) {
        strip_model_button_motion_controller(widget);
    }
    return TRUE;
}

void ensure_model_button_map_hook()
{
    static bool s_hooked = false;
    if (s_hooked) return;
    GType mb_type = g_type_from_name("GtkModelButton");
    if (mb_type == G_TYPE_INVALID) return;

    guint map_signal_id = g_signal_lookup("map", GTK_TYPE_WIDGET);
    if (map_signal_id != 0) {
        g_signal_add_emission_hook(map_signal_id, 0, on_model_button_map_hook, nullptr, nullptr);
        s_hooked = true;
    }
}

gboolean on_popover_menu_show_hook(
    GSignalInvocationHint* /*ihint*/,
    guint /*n_param_values*/,
    const GValue* param_values,
    gpointer /*data*/)
{
    GObject* obj = G_OBJECT(g_value_get_object(&param_values[0]));
    if (!obj || !GTK_IS_POPOVER_MENU(obj)) return TRUE;

    GtkPopoverMenu* menu = GTK_POPOVER_MENU(obj);

    // Upgrade any remaining sliding GtkPopoverMenu (including Libadwaita AdwTabBar /
    // AdwTabOverview tab context menus and WebKitGTK page context menus) to nested
    // cascading submenus so hovering opens them everywhere in Cirrus.
    if (g_object_get_data(obj, kKeepSlidingKey) == nullptr &&
        (gtk_popover_menu_get_flags(menu) & GTK_POPOVER_MENU_NESTED) == 0)
    {
        gtk_popover_menu_set_flags(menu, GTK_POPOVER_MENU_NESTED);
    }

    if (gtk_popover_menu_get_flags(menu) & GTK_POPOVER_MENU_NESTED) {
        attach_menu_hover_controller(menu);
        strip_descendant_model_buttons(GTK_WIDGET(menu));
        ensure_model_button_map_hook();
    }

    return TRUE;
}

gboolean add_child_walk_submenus(GtkWidget* widget, GtkWidget* child, const char* id)
{
    if (!widget) return FALSE;
    if (is_model_button(widget)) {
        GtkPopoverMenu* sub = get_model_button_submenu(widget);
        if (sub) {
            gboolean ok = popover_menu_add_child_recursive(sub, child, id);
            g_object_unref(sub);
            if (ok) return TRUE;
        }
        return FALSE;
    }
    for (GtkWidget* c = gtk_widget_get_first_child(widget);
         c != nullptr;
         c = gtk_widget_get_next_sibling(c))
    {
        if (GTK_IS_POPOVER(c)) continue;
        if (add_child_walk_submenus(c, child, id)) {
            return TRUE;
        }
    }
    return FALSE;
}

} // namespace

bool point_in_triangle(MenuPoint p, MenuPoint a, MenuPoint b, MenuPoint c)
{
    const double d1 = cross2d(a, b, p);
    const double d2 = cross2d(b, c, p);
    const double d3 = cross2d(c, a, p);

    constexpr double kEps = 1e-6;
    const bool has_neg = (d1 < -kEps) || (d2 < -kEps) || (d3 < -kEps);
    const bool has_pos = (d1 > kEps) || (d2 > kEps) || (d3 > kEps);
    return !(has_neg && has_pos);
}

bool is_aiming_toward_submenu(
    MenuPoint origin,
    MenuPoint cur,
    const MenuRect& submenu_rect,
    bool submenu_on_right,
    double vertical_pad_px)
{
    if (submenu_rect.w <= 0.0 || submenu_rect.h <= 0.0) return false;

    const double dx = cur.x - origin.x;
    if (submenu_on_right) {
        if (dx <= 0.0) return false;
    } else {
        if (dx >= 0.0) return false;
    }

    double edge_x = submenu_on_right ? submenu_rect.x : (submenu_rect.x + submenu_rect.w);

    // If the submenu slightly overlaps the parent menu's border, project the target edge
    // forward so the aiming cone never collapses or inverts.
    if (submenu_on_right && edge_x <= origin.x + 2.0) {
        edge_x = std::max(submenu_rect.x + submenu_rect.w * 0.25, origin.x + 24.0);
    } else if (!submenu_on_right && edge_x >= origin.x - 2.0) {
        edge_x = std::min(submenu_rect.x + submenu_rect.w * 0.75, origin.x - 24.0);
    }

    const MenuPoint v1{edge_x, submenu_rect.y - vertical_pad_px, 0};
    const MenuPoint v2{edge_x, submenu_rect.y + submenu_rect.h + vertical_pad_px, 0};
    return point_in_triangle(cur, origin, v1, v2);
}

void SafeTriangleTracker::reset()
{
    m_count = 0;
    m_head = 0;
    m_has_anchor = false;
    m_best_toward_x = 0.0;
    m_last_progress_y = 0.0;
}

void SafeTriangleTracker::anchor_at(MenuPoint pt, bool submenu_on_right)
{
    m_count = 1;
    m_head = 0;
    m_trail[0] = pt;
    m_has_anchor = true;
    m_submenu_on_right = submenu_on_right;
    m_best_toward_x = pt.x;
    m_last_progress_y = pt.y;
}

void SafeTriangleTracker::record_sample(MenuPoint pt)
{
    if (m_count < kMaxTrail) {
        const std::size_t idx = (m_head + m_count) % kMaxTrail;
        m_trail[idx] = pt;
        ++m_count;
    } else {
        m_trail[m_head] = pt;
        m_head = (m_head + 1) % kMaxTrail;
    }
}

MenuPoint SafeTriangleTracker::pick_origin(MenuPoint cur) const
{
    if (m_count == 0) return cur;

    MenuPoint best = m_trail[m_head];
    for (std::size_t i = 0; i < m_count; ++i) {
        const MenuPoint& s = m_trail[(m_head + i) % kMaxTrail];
        if (cur.time_us - s.time_us <= kTrailWindowUs) {
            best = s;
            break;
        }
    }
    return best;
}

bool SafeTriangleTracker::should_hold_submenu(
    MenuPoint cur,
    const MenuRect& submenu_rect,
    bool submenu_on_right,
    double vertical_pad_px)
{
    if (!m_has_anchor || m_submenu_on_right != submenu_on_right) {
        return false;
    }

    // Immediate exit if the user reverses away from the submenu past tolerance.
    if (submenu_on_right) {
        if (cur.x < m_best_toward_x - kRetreatTolerancePx) {
            record_sample(cur);
            return false;
        }
    } else {
        if (cur.x > m_best_toward_x + kRetreatTolerancePx) {
            record_sample(cur);
            return false;
        }
    }

    // Track horizontal progress toward the submenu; if user moves strictly vertically
    // past kPureVerticalEscapePx without advancing toward the submenu, exit immediately.
    const bool made_progress = submenu_on_right
        ? (cur.x > m_best_toward_x + 1.0)
        : (cur.x < m_best_toward_x - 1.0);
    if (made_progress) {
        m_best_toward_x = cur.x;
        m_last_progress_y = cur.y;
    } else if (std::abs(cur.y - m_last_progress_y) >= kPureVerticalEscapePx) {
        record_sample(cur);
        return false;
    }

    const MenuPoint origin = pick_origin(cur);
    const bool inside = is_aiming_toward_submenu(
        origin, cur, submenu_rect, submenu_on_right, vertical_pad_px);
    record_sample(cur);
    return inside;
}

void install_menu_hover_controller()
{
    static bool s_installed = false;
    if (s_installed) return;
    s_installed = true;

    // Ensure GTK_TYPE_POPOVER_MENU class is registered before attaching the emission hook.
    g_type_class_unref(g_type_class_ref(GTK_TYPE_POPOVER_MENU));

    const guint show_signal_id = g_signal_lookup("show", GTK_TYPE_WIDGET);
    if (show_signal_id != 0) {
        g_signal_add_emission_hook(show_signal_id, 0, on_popover_menu_show_hook, nullptr, nullptr);
    }
}

gboolean popover_menu_add_child_recursive(
    GtkPopoverMenu* menu,
    GtkWidget* child,
    const char* id)
{
    if (!menu || !child || !id) return FALSE;
    if (gtk_popover_menu_add_child(menu, child, id)) {
        return TRUE;
    }
    return add_child_walk_submenus(GTK_WIDGET(menu), child, id);
}

} // namespace cirruskit
