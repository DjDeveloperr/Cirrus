#include "dialog_util.h"
#include <algorithm>
#include <cmath>
#include <common/src/log.h>
#include <string>
#include <common/src/uuid.h>
#include <common/src/defer.h>

namespace orion::gtk {

GtkWindow*
get_parent_window(GtkWidget* widget)
{
    if (!widget) return NULL;
    GtkWidget* current = GTK_WIDGET(widget);
    do {
        current = gtk_widget_get_parent(current);
        if (GTK_IS_WINDOW(current)) {
            return GTK_WINDOW(current);
        }
    } while (current != NULL);
    return NULL;
}

AdwDialog*
get_parent_adw_dialog(GtkWidget* widget)
{
    if (!widget) return NULL;
    GtkWidget* current = GTK_WIDGET(widget);
    do {
        current = gtk_widget_get_parent(current);
        if (ADW_IS_DIALOG(current)) {
            return ADW_DIALOG(current);
        }
    } while (current != NULL);
    return NULL;
}

GtkWidget*
get_child_by_name(GtkWidget* parent, const char* name)
{
    GtkWidget* child = gtk_widget_get_first_child(parent);
    while (child) {
        const char* child_name = gtk_widget_get_name(child);
        if (g_strcmp0(child_name, name) == 0) {
            return child;
        }
        child = gtk_widget_get_next_sibling(child);
    }
    return NULL;
}

std::vector<GtkWidget*>
get_descendants_by_name(GtkWidget* root, const char* type_name)
{
    std::vector<GtkWidget*> result;

    GtkWidget* child = gtk_widget_get_first_child(root);
    while (child != NULL) {
        if (strcmp(gtk_widget_get_name(child), type_name) == 0) {
            result.push_back(child);
        }

        auto sub_result = get_descendants_by_name(child, type_name);
        result.insert(result.end(), sub_result.begin(), sub_result.end());

        child = gtk_widget_get_next_sibling(child);
    }

    return result;
}

void
get_descendants(GtkWidget* root, std::vector<GtkWidget*>* out_result)
{
    GtkWidget* child = gtk_widget_get_first_child(root);
    while (child != NULL) {
        out_result->push_back(child);

        get_descendants(child, out_result);

        child = gtk_widget_get_next_sibling(child);
    }
}

gboolean
is_widget_at_position(GtkWidget* widget, double x, double y, GtkWidget* origin)
{
    GtkWidget *picked = gtk_widget_pick(origin, x, y, GTK_PICK_DEFAULT);
    while (picked) {
        if (picked == widget) {
            return TRUE;
        }
        picked = gtk_widget_get_parent(picked);
    }
    return FALSE;
}

int
get_children_count(GtkWidget* parent)
{
    int count = 0;

    for (GtkWidget *child = gtk_widget_get_first_child(parent);
         child != NULL;
         child = gtk_widget_get_next_sibling(child))
    {
        count++;
    }

    return count;
}

// Note that unfortunately AdwTab widgets do not have to be ordered in the widget tree in
// the same order as adw_tab_view_get_nth_page() order - when the user reorders tabs
// by dragging them, AdwTab widgets in the tree may stay at the same position.
int
get_adw_tab_index(GtkWidget* adw_tab, GtkWidget* root)
{
    std::vector<GtkWidget*> adw_tabs = get_descendants_by_name(root, "AdwTab");

    // order vector by x position
    std::sort(adw_tabs.begin(), adw_tabs.end(), [root](GtkWidget* a, GtkWidget* b) {
        graphene_rect_t a_bounds{}, b_bounds{};

        if (!gtk_widget_compute_bounds(a, root, &a_bounds)) {
            log_error("get_adw_tab_index: failed to compute bounds for tab");
            return false;
        }

        if (!gtk_widget_compute_bounds(b, root, &b_bounds)) {
            log_error("get_adw_tab_index: failed to compute bounds for tab");
            return false;
        }

        if (a_bounds.origin.x == b_bounds.origin.x) {
            //log_warning("get_adw_tab_index: two tabs have the same x position");
            return false;
        }
        return a_bounds.origin.x < b_bounds.origin.x;
    });

    for (size_t i = 0; i < adw_tabs.size(); i++) {
        if (adw_tabs[i] == adw_tab) {
            return static_cast<int>(i);
        }
    }
    return -1; // not found
}

// Uses a trick to find the AdwTabPage corresponding to the given AdwTab widget - we
// temporarily set a unique tooltip on each AdwTabPage (one by one) and then we check
// which AdwTab has that tooltip. Then we restore the original tooltip.
AdwTabPage*
get_adw_tab_page_by_adw_tab(GtkWidget* adw_tab, AdwTabBar* tab_bar)
{
    AdwTabView* tab_view = adw_tab_bar_get_view(tab_bar);
    int n_pages = adw_tab_view_get_n_pages(tab_view);
    std::vector<GtkWidget*> adw_tabs = get_descendants_by_name(GTK_WIDGET(tab_bar), "AdwTab");

    for (int i = 0; i < n_pages; i++) {
        AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
        std::string original_tooltip = std::string(adw_tab_page_get_tooltip(page));
        std::string uuid = orion::generate_uuid_v4(); // arbitrary unique identifier
        adw_tab_page_set_tooltip(page, uuid.c_str());
        
        for (auto tab : adw_tabs) {
            log_nop("AdwTab: addr=%p tooltip=%s", tab, gtk_widget_get_tooltip_text(tab));
        }

        if (strcmp(gtk_widget_get_tooltip_text(adw_tab), uuid.c_str()) == 0) {
            adw_tab_page_set_tooltip(page, original_tooltip.c_str()); // restore original tooltip
            return page;
        }

        adw_tab_page_set_tooltip(page, original_tooltip.c_str()); // restore original tooltip
    }

    return NULL; // page not found
}

bool
is_widget_safe_for_popover_parent(GtkWidget* widget)
{
    if (!GTK_IS_WIDGET(widget))
        return false;

    GtkRoot* root = gtk_widget_get_root(widget);
    if (!GTK_IS_WINDOW(root))  // Must be inside a real toplevel window
        return false;

    GtkWidget* parent = gtk_widget_get_parent(widget);
    if (parent && GTK_IS_POPOVER(parent))
        return false;  // Avoid attaching popover to a widget inside another popover

    // Additional optional checks:
    // - Ensure the widget is realized and mapped (visible)
    if (!gtk_widget_get_realized(widget) || !gtk_widget_get_mapped(widget))
        return false;

    // - Ensure the toplevel window is visible
    GtkWindow* window = GTK_WINDOW(root);
    if (!gtk_window_is_active(window) || !gtk_widget_get_visible(GTK_WIDGET(window)))
        return false;

    return true;
}

void
widget_unparent_wrapper(gpointer ptr)
{
    gtk_widget_unparent(GTK_WIDGET(ptr));
}

void
remove_all_children_from_box(GtkBox* box)
{
    GtkWidget* child = NULL;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(box))) != NULL) {
        gtk_box_remove(box, child);
    }
}

enum class MoveChildPosition {
    append_to_end,
    prepend_to_start,
    after_sibling,
    before_sibling,
};

struct MoveChildQuery {
    GtkBox* source{};
    GtkWidget* child{};
    GtkBox* target{};
    MoveChildPosition position{};
    GtkWidget* sibling{}; // used only for after_sibling and before_sibling positions
};

static void
move_child_from_box_to_box_impl(const MoveChildQuery& query)
{
    if (!query.child) {
        orion::log_warning("%s: child is NULL", __func__);
        return;
    }

    // We have to take a reference to the child before removing it from the box, otherwise
    // it can be destroyed prematurely if it is not referenced anywhere else.
    g_object_ref(query.child);
    defer([query]{ g_object_unref(query.child); });

    gtk_box_remove(query.source, query.child);
    if (query.position == MoveChildPosition::append_to_end) {
        gtk_box_append(query.target, query.child);
    } else if (query.position == MoveChildPosition::prepend_to_start) {
        gtk_box_prepend(query.target, query.child);
    } else if (query.position == MoveChildPosition::after_sibling) {
        gtk_box_insert_child_after(query.target, query.child, query.sibling);
    } else if (query.position == MoveChildPosition::before_sibling) {
        // Should be equivalent to non-existent gtk_box_insert_child_before function
        gtk_widget_insert_before(query.child, GTK_WIDGET(query.target), query.sibling);
    }
}

void
move_child_from_box_to_box(GtkBox* source, GtkWidget* child, GtkBox* target)
{
    move_child_from_box_to_box_impl(MoveChildQuery{
        .source = source, 
        .child = child,
        .target = target,
        .position = MoveChildPosition::append_to_end,
    });
}

void
move_child_from_box_to_box_start(GtkBox* source, GtkWidget* child, GtkBox* target)
{
    move_child_from_box_to_box_impl(MoveChildQuery{
        .source = source,
        .child = child,
        .target = target,
        .position = MoveChildPosition::prepend_to_start,
    });
}

void
move_child_from_box_to_box_after_sibling(GtkBox* source, GtkWidget* child, GtkBox* target, GtkWidget* sibling)
{
    move_child_from_box_to_box_impl(MoveChildQuery{
        .source = source,
        .child = child,
        .target = target,
        .position = MoveChildPosition::after_sibling,
        .sibling = sibling,
    });
}

void
move_child_from_box_to_box_before_sibling(GtkBox* source, GtkWidget* child, GtkBox* target, GtkWidget* sibling)
{
    move_child_from_box_to_box_impl(MoveChildQuery{
        .source = source,
        .child = child,
        .target = target,
        .position = MoveChildPosition::before_sibling,
        .sibling = sibling,
    });
}

void
move_all_children_from_box_to_box(GtkBox* source, GtkBox* target)
{
    GtkWidget* child = NULL;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(source))) != NULL) {
        move_child_from_box_to_box(source, child, target);
    }
}

void
clamp_popover_to_window(GtkPopover* popover, GtkWidget* anchor, int y_offset, int edge_margin)
{
    if (!popover || !GTK_IS_POPOVER(popover)) {
        return;
    }

    GtkWidget* parent = anchor ? anchor : gtk_widget_get_parent(GTK_WIDGET(popover));
    if (!parent) {
        return;
    }

    GtkRoot* root = gtk_widget_get_root(parent);
    if (!root || !GTK_IS_WIDGET(root)) {
        return;
    }
    GtkWidget* root_widget = GTK_WIDGET(root);
    if (GtkWindow* enclosing_win = GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : get_parent_window(parent)) {
        graphene_point_t test_zero = GRAPHENE_POINT_INIT(0.0f, 0.0f);
        graphene_point_t test_out{};
        if (gtk_widget_compute_point(parent, GTK_WIDGET(enclosing_win), &test_zero, &test_out)) {
            root_widget = GTK_WIDGET(enclosing_win);
        }
    }
    const double win_w = static_cast<double>(gtk_widget_get_width(root_widget));
    if (win_w <= 0.0) {
        return;
    }

    // Measure popover's natural width. Note: gtk_widget_measure() on an invisible GtkPopover
    // returns 0 in GTK4, so fall back to measuring its child (plus popover chrome padding)
    // when called prior to gtk_popover_popup().
    int min_w = 0;
    int nat_w = 0;
    if (gtk_widget_get_visible(GTK_WIDGET(popover))) {
        gtk_widget_measure(GTK_WIDGET(popover), GTK_ORIENTATION_HORIZONTAL, -1, &min_w, &nat_w, nullptr, nullptr);
    }
    double pop_w = static_cast<double>(std::max(min_w, nat_w));
    if (pop_w <= 0.0) {
        if (GtkWidget* child = gtk_popover_get_child(popover)) {
            int cmin = 0;
            int cnat = 0;
            gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1, &cmin, &cnat, nullptr, nullptr);
            if (std::max(cmin, cnat) > 0) {
                // Account for popover contents padding/border when popover itself isn't realized yet.
                pop_w = static_cast<double>(std::max(cmin, cnat)) + 24.0;
            }
        }
    }
    if (pop_w <= 0.0) {
        int req_w = -1;
        gtk_widget_get_size_request(GTK_WIDGET(popover), &req_w, nullptr);
        if (req_w > 0) {
            pop_w = static_cast<double>(req_w);
        }
    }
    if (pop_w <= 0.0) {
        pop_w = static_cast<double>(gtk_widget_get_width(GTK_WIDGET(popover)));
    }
    if (pop_w <= 0.0) {
        return;
    }

    const GtkPositionType pos = gtk_popover_get_position(popover);
    if (pos != GTK_POS_BOTTOM && pos != GTK_POS_TOP) {
        return;
    }

    // Determine anchor rect in root window coordinates.
    double anchor_left = 0.0;
    double anchor_right = 0.0;
    double anchor_center_x = 0.0;
    GdkRectangle pt{};
    if (gtk_popover_get_pointing_to(popover, &pt)) {
        graphene_point_t p0 = GRAPHENE_POINT_INIT(static_cast<float>(pt.x), static_cast<float>(pt.y));
        graphene_point_t p1 = GRAPHENE_POINT_INIT(static_cast<float>(pt.x + pt.width), static_cast<float>(pt.y + pt.height));
        graphene_point_t r0{}, r1{};
        if (!gtk_widget_compute_point(parent, root_widget, &p0, &r0) ||
            !gtk_widget_compute_point(parent, root_widget, &p1, &r1)) {
            return;
        }
        anchor_left = std::min(static_cast<double>(r0.x), static_cast<double>(r1.x));
        anchor_right = std::max(static_cast<double>(r0.x), static_cast<double>(r1.x));
        anchor_center_x = (anchor_left + anchor_right) * 0.5;
    } else {
        graphene_rect_t bounds{};
        if (!gtk_widget_compute_bounds(parent, root_widget, &bounds)) {
            return;
        }
        anchor_left = static_cast<double>(bounds.origin.x);
        anchor_right = static_cast<double>(bounds.origin.x + bounds.size.width);
        anchor_center_x = anchor_left + static_cast<double>(bounds.size.width) * 0.5;
    }

    // Normalize alignment to GTK_ALIGN_CENTER so offset math is completely deterministic
    // regardless of whether callers previously set GTK_ALIGN_START / GTK_ALIGN_END.
    gtk_widget_set_halign(GTK_WIDGET(popover), GTK_ALIGN_CENTER);

    const double margin = static_cast<double>(std::max(0, edge_margin));
    double min_left = margin;
    double max_left = win_w - margin - pop_w;
    double desired_left = 0.0;
    if (max_left < min_left) {
        // Popover wider than window: center within window.
        desired_left = (win_w - pop_w) * 0.5;
    } else {
        desired_left = std::clamp(anchor_center_x - pop_w * 0.5, min_left, max_left);
    }

    const double desired_center_x = desired_left + pop_w * 0.5;
    const int x_offset = static_cast<int>(std::lround(desired_center_x - anchor_center_x));
    gtk_popover_set_offset(popover, x_offset, y_offset);
    if (gtk_widget_get_visible(GTK_WIDGET(popover))) {
        gtk_popover_present(popover);
    }
}

namespace {

struct PopoverWindowClampData {
    int y_offset;
    int edge_margin;
};

void
on_popover_window_clamp_show(GtkWidget* widget, gpointer user_data)
{
    auto* cfg = static_cast<PopoverWindowClampData*>(user_data);
    if (!cfg || !GTK_IS_POPOVER(widget)) {
        return;
    }
    clamp_popover_to_window(GTK_POPOVER(widget), nullptr, cfg->y_offset, cfg->edge_margin);
}

} // namespace

void
install_popover_window_clamp(GtkPopover* popover, int y_offset, int edge_margin)
{
    if (!popover || !GTK_IS_POPOVER(popover)) {
        return;
    }
    if (g_object_get_data(G_OBJECT(popover), "orion-window-clamp-installed") != nullptr) {
        return;
    }
    auto* cfg = new PopoverWindowClampData{y_offset, edge_margin};
    g_object_set_data_full(
        G_OBJECT(popover),
        "orion-window-clamp-installed",
        cfg,
        +[](gpointer p) { delete static_cast<PopoverWindowClampData*>(p); });
    g_signal_connect(popover, "show", G_CALLBACK(on_popover_window_clamp_show), cfg);
}

} // namespace orion::gtk