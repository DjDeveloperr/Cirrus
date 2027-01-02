#define ENABLE_VERBOSE_LOGS 0

#include "trackpad_gestures.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include <common/src/log.h>

#include "liquid_glass_view.h"
#include "main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webkit_webview.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <jsc/jsc.h>
#include <webkit/webkit.h>
#endif

// Custom GPU-rotated symbolic refresh icon for finger-tracked pull-to-refresh
struct _OrionRefreshIcon {
    GtkWidget parent_instance;
    float angle_deg;
    int pixel_size;
};

#define ORION_TYPE_REFRESH_ICON (orion_refresh_icon_get_type())
G_DECLARE_FINAL_TYPE(OrionRefreshIcon, orion_refresh_icon, ORION, REFRESH_ICON, GtkWidget)
G_DEFINE_TYPE(OrionRefreshIcon, orion_refresh_icon, GTK_TYPE_WIDGET)

static void
orion_refresh_icon_measure(
    GtkWidget* widget,
    GtkOrientation /*orientation*/,
    int /*for_size*/,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionRefreshIcon* self = ORION_REFRESH_ICON(widget);
    *minimum = self->pixel_size;
    *natural = self->pixel_size;
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
orion_refresh_icon_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionRefreshIcon* self = ORION_REFRESH_ICON(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) return;

    GdkDisplay* display = gtk_widget_get_display(widget);
    if (!display) return;

    GtkIconTheme* theme = gtk_icon_theme_get_for_display(display);
    GtkIconPaintable* icon = gtk_icon_theme_lookup_icon(
        theme,
        "sf-arrow-clockwise-symbolic",
        nullptr,
        self->pixel_size,
        gtk_widget_get_scale_factor(widget),
        gtk_widget_get_direction(widget),
        GTK_ICON_LOOKUP_FORCE_SYMBOLIC);
    if (!icon) return;

    GdkRGBA fg{};
    gtk_widget_get_color(widget, &fg);

    const float sz = static_cast<float>(self->pixel_size);
    const graphene_point_t center = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f);
    const graphene_point_t neg_half = GRAPHENE_POINT_INIT(-sz * 0.5f, -sz * 0.5f);

    gtk_snapshot_save(snapshot);
    gtk_snapshot_translate(snapshot, &center);
    gtk_snapshot_rotate(snapshot, self->angle_deg);
    gtk_snapshot_translate(snapshot, &neg_half);
    if (GTK_IS_SYMBOLIC_PAINTABLE(icon)) {
        gtk_symbolic_paintable_snapshot_symbolic(
            GTK_SYMBOLIC_PAINTABLE(icon), snapshot, sz, sz, &fg, 1);
    } else {
        gdk_paintable_snapshot(GDK_PAINTABLE(icon), snapshot, sz, sz);
    }
    gtk_snapshot_restore(snapshot);

    g_object_unref(icon);
}

static void
orion_refresh_icon_class_init(OrionRefreshIconClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->measure = orion_refresh_icon_measure;
    widget_class->snapshot = orion_refresh_icon_snapshot;
}

static void
orion_refresh_icon_init(OrionRefreshIcon* self)
{
    self->angle_deg = 0.0f;
    self->pixel_size = 12;
    gtk_widget_set_can_target(GTK_WIDGET(self), FALSE);
}

static GtkWidget*
orion_refresh_icon_new(int pixel_size)
{
    OrionRefreshIcon* self = ORION_REFRESH_ICON(g_object_new(ORION_TYPE_REFRESH_ICON, nullptr));
    self->pixel_size = std::max(10, pixel_size);
    return GTK_WIDGET(self);
}

static void
orion_refresh_icon_set_angle(GtkWidget* widget, double angle_deg)
{
    if (!widget || !ORION_IS_REFRESH_ICON(widget)) return;
    OrionRefreshIcon* self = ORION_REFRESH_ICON(widget);
    float next = static_cast<float>(angle_deg);
    if (std::abs(self->angle_deg - next) < 0.15f) return;
    self->angle_deg = next;
    gtk_widget_queue_draw(widget);
}

namespace orion::gtk {

namespace {

// Two-finger horizontal swipe tuning (logical pixels) — deliberate thresholds prevent accidental triggers
constexpr double kSwipeDeadzonePx = 24.0;
constexpr double kVerticalLockDeadzonePx = 12.0;
constexpr double kSwipeHorizontalRatio = 2.0;
constexpr gint64 kSwipeProbeFailOpenUs = 160000; // 160ms max wait if page JS is busy/loading
constexpr double kSwipeCommitThresholdPx = 92.0;
constexpr double kSwipeFlickMinDistPx = 48.0;
constexpr double kSwipeFlickMinVelPxPerSec = 380.0;
constexpr double kSwipeReverseSwitchPx = 18.0;
constexpr double kSwipeMaxTravelPx = 76.0;
constexpr double kSwipeResistanceTauPx = 96.0;
constexpr double kSwipeFadeInPx = 26.0;
constexpr int kSwipePillFallbackSizePx = 24;
constexpr int kSwipePillEdgePaddingPx = 10;
constexpr double kGesturePillMinScale = 0.78;
constexpr double kGesturePillArmedBumpScale = 0.04;
constexpr gint64 kSwipeSpringBackDurationUs = 190000; // 190ms smooth spring-back
constexpr gint64 kSwipeFadeOutDurationUs = 115000;    // 115ms crisp slide-back before committing nav
constexpr guint kSwipeInactivityTimeoutMs = 2500;     // Safety net only (never fires while briefly pausing fingers)

// Two-finger pinch-to-zoom & Tab Overview tuning
constexpr double kMagnificationMin = 1.0;
constexpr double kMagnificationMax = 3.0;
constexpr double kLayoutZoomMin = 0.50;
constexpr double kLayoutZoomMax = 3.00;
constexpr double kMagnificationSnapThreshold = 1.04;
constexpr double kMagnificationActiveThreshold = 1.02;
constexpr double kLayoutZoomSnapEpsilon = 0.03;
constexpr double kPinchFallbackOutScale = 1.02;
constexpr double kPinchFallbackInScale = 0.98;
constexpr double kCtrlScrollStepPx = 42.0;
constexpr gint64 kCtrlScrollResetUs = 350000;
constexpr double kPinchOverviewTrackStartScale = 0.965;
constexpr double kPinchOverviewOpenScale = 0.89;
constexpr double kPinchOverviewReleaseOpenScale = 0.978;
constexpr double kPinchOverviewMaxOutScale = 1.04;
constexpr double kPinchOverviewCloseScale = 1.12;
constexpr double kPinchOverviewReleaseCloseScale = 1.06;
constexpr gint64 kPinchResetDurationUs = 90000;
constexpr guint kZoomHudHideDelayMs = 1100;

// iOS / macOS UIScrollView rubberband, pull-to-refresh & critically-damped spring tuning
constexpr double kRubberbandCoeff = 0.55;
constexpr double kRubberbandMaxOffsetPx = 150.0;
constexpr double kPullRefreshRevealStartPx = 44.0;
constexpr double kPullRefreshThresholdPx = 114.0;
constexpr int kPullRefreshTopPaddingPx = 10;
constexpr double kPullRefreshMaxPullDeg = 270.0;
constexpr double kPullRefreshOverpullMaxDeg = 30.0;
constexpr double kPullRefreshReleaseSpinVelDegPerSec = 320.0;
constexpr double kPullRefreshDownScrollCancelPx = 60.0;
constexpr double kRubberSpringOmega = 16.5;       // rad/s (~340ms crisp settle)
constexpr double kRubberSettleEpsPx = 0.25;
constexpr double kRubberSettleVelEps = 4.0;
constexpr gint64 kEdgeReprobeIntervalUs = 60000;  // 60ms mid-scroll edge refresh

double compute_pull_refresh_angle(double visual_y)
{
    if (visual_y <= kPullRefreshRevealStartPx) {
        return 0.0;
    }
    const double span = std::max(1.0, kPullRefreshThresholdPx - kPullRefreshRevealStartPx);
    if (visual_y <= kPullRefreshThresholdPx) {
        const double progress = (visual_y - kPullRefreshRevealStartPx) / span;
        return progress * kPullRefreshMaxPullDeg;
    }
    // Past the arm threshold, asymptotically damp rotation so holding or pulling further
    // never spins the icon frantically (hard-capped under 300 degrees).
    const double excess = visual_y - kPullRefreshThresholdPx;
    return kPullRefreshMaxPullDeg + kPullRefreshOverpullMaxDeg * std::tanh(excess / 36.0);
}

// Three-finger vertical swipe between tabs tuning
constexpr double kThreeFingerDeadzonePx = 8.0;
constexpr double kThreeFingerHorizontalRejectPx = 24.0;
constexpr double kThreeFingerVerticalRatio = 1.05;
constexpr double kThreeFingerTabThresholdPx = 56.0;
constexpr double kThreeFingerCommitProgress = 0.34;
constexpr double kThreeFingerFlickMinProgress = 0.12;
constexpr double kThreeFingerFlickMinVelP = 2.6;
constexpr double kThreeFingerEdgeMaxProgress = 0.28;
constexpr cirruskit::SpringConfig kThreeFingerSpringConfig{460.0f, 36.0f, 1.0f};

void set_pill_scale(GtkWidget* pill, double scale)
{
    if (!pill) return;
    int milli = static_cast<int>(std::lround(std::clamp(scale, 0.25, 1.40) * 1000.0));
    g_object_set_data(G_OBJECT(pill), "orion-pill-scale", GINT_TO_POINTER(milli));
}

void set_pill_tx(GtkWidget* pill, double tx)
{
    if (!pill) return;
    int milli = static_cast<int>(std::lround(std::clamp(tx, -300.0, 300.0) * 1000.0));
    g_object_set_data(G_OBJECT(pill), "orion-pill-tx", GINT_TO_POINTER(milli));
}

double compute_swipe_pill_tx(bool is_back, double gap_px)
{
    const double extra = std::max(
        0.0,
        (gap_px - static_cast<double>(kSwipePillFallbackSizePx)) * 0.5 -
            static_cast<double>(kSwipePillEdgePaddingPx));
    return is_back ? extra : -extra;
}

constexpr const char* kGestureProbeWorld = "orion-trackpad-gesture-probe-world";

// Apple UIScrollView / NSScrollView exact rubberband resistance curve
double compute_apple_rubberband(double raw_offset, double dimension)
{
    if (raw_offset == 0.0) return 0.0;
    const double d = std::max(dimension, 320.0);
    const double a = std::abs(raw_offset);
    double visual = (1.0 - 1.0 / ((a * kRubberbandCoeff / d) + 1.0)) * d;
    visual = std::min(visual, kRubberbandMaxOffsetPx);
    return (raw_offset >= 0.0) ? visual : -visual;
}

double inverse_apple_rubberband(double visual_offset, double dimension)
{
    if (visual_offset == 0.0) return 0.0;
    const double d = std::max(dimension, 320.0);
    const double y = std::min(std::abs(visual_offset), std::min(kRubberbandMaxOffsetPx, d * 0.92));
    const double raw = (y * d) / (kRubberbandCoeff * std::max(1.0, d - y));
    return (visual_offset >= 0.0) ? raw : -raw;
}

// Logarithmic rubberband curve matching macOS Safari / Arc edge resistance
double compute_swipe_travel(double raw_distance)
{
    if (raw_distance <= 0.0) return 0.0;
    return kSwipeMaxTravelPx * (1.0 - std::exp(-raw_distance / kSwipeResistanceTauPx));
}

double ease_out_cubic(double t)
{
    double inv = 1.0 - std::clamp(t, 0.0, 1.0);
    return 1.0 - inv * inv * inv;
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
double get_webview_magnification(WebKitWebView* webview)
{
    if (!webview) return 1.0;
#if WEBKIT_CHECK_VERSION(2, 54, 0)
    return webkit_web_view_get_magnification(webview);
#else
    return 1.0;
#endif
}

void set_webview_magnification(WebKitWebView* webview, double mag)
{
    if (!webview) return;
#if WEBKIT_CHECK_VERSION(2, 54, 0)
    webkit_web_view_set_magnification(webview, mag);
#else
    (void)mag;
#endif
}

int64_t compute_effective_zoom_percent(WebKitWebView* webview)
{
    if (!webview) return 100;
    double layout_zoom = webkit_web_view_get_zoom_level(webview);
    double mag = get_webview_magnification(webview);
    return std::llround(layout_zoom * mag * 100.0);
}
#endif

} // namespace

TrackpadGestures::TrackpadGestures(const TrackpadGestureWidgets& widgets)
    : m_widgets(widgets)
    , m_alive(std::make_shared<bool>(true))
{
    g_weak_ref_init(&m_observed_webview_ref, nullptr);
    g_weak_ref_init(&m_pinch_target_page_ref, nullptr);

    if (m_widgets.page_tabview_box) {
        // Track cursor position in page_tabview_box coordinates for accurate JS scroll-edge probing
        GtkEventController* motion = gtk_event_controller_motion_new();
        gtk_event_controller_set_propagation_phase(motion, GTK_PHASE_CAPTURE);
        g_signal_connect(motion, "enter", G_CALLBACK(on_motion), this);
        g_signal_connect(motion, "motion", G_CALLBACK(on_motion), this);
        gtk_widget_add_controller(m_widgets.page_tabview_box, motion);

        // Continuous two-finger touchpad scroll controller with kinetic velocity reporting
        GtkEventController* scroll = gtk_event_controller_scroll_new(
            static_cast<GtkEventControllerScrollFlags>(
                GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES | GTK_EVENT_CONTROLLER_SCROLL_KINETIC));
        gtk_event_controller_set_propagation_phase(scroll, GTK_PHASE_CAPTURE);
        g_signal_connect(scroll, "scroll-begin", G_CALLBACK(on_scroll_begin), this);
        g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), this);
        g_signal_connect(scroll, "scroll-end", G_CALLBACK(on_scroll_end), this);
        g_signal_connect(scroll, "decelerate", G_CALLBACK(on_scroll_decelerate), this);
        gtk_widget_add_controller(m_widgets.page_tabview_box, scroll);

        // Non-interfering two-finger touchpad pinch observer (works alongside WebKitGTK's
        // native GtkGestureZoom without sequence-claiming conflicts)
        GtkEventController* page_pinch = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(page_pinch, GTK_PHASE_CAPTURE);
        g_signal_connect(page_pinch, "event", G_CALLBACK(on_pinch_event), this);
        gtk_widget_add_controller(m_widgets.page_tabview_box, page_pinch);
    }

    if (m_widgets.tab_overview) {
        // Track cursor inside Tab Overview so pinching out zooms directly into the hovered tab card
        GtkEventController* overview_motion = gtk_event_controller_motion_new();
        gtk_event_controller_set_propagation_phase(overview_motion, GTK_PHASE_CAPTURE);
        g_signal_connect(overview_motion, "enter", G_CALLBACK(on_overview_motion), this);
        g_signal_connect(overview_motion, "motion", G_CALLBACK(on_overview_motion), this);
        gtk_widget_add_controller(GTK_WIDGET(m_widgets.tab_overview), overview_motion);

        // Pinch-out inside Tab Overview closes it cleanly into the hovered tab (mirrors macOS Safari)
        GtkEventController* overview_pinch = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(overview_pinch, GTK_PHASE_CAPTURE);
        g_signal_connect(overview_pinch, "event", G_CALLBACK(on_pinch_event), this);
        gtk_widget_add_controller(GTK_WIDGET(m_widgets.tab_overview), overview_pinch);
    }

    if (m_widgets.pull_refresh_pill && GTK_IS_BOX(m_widgets.pull_refresh_pill)) {
        while (GtkWidget* ch = gtk_widget_get_first_child(m_widgets.pull_refresh_pill)) {
            gtk_box_remove(GTK_BOX(m_widgets.pull_refresh_pill), ch);
        }
        m_pull_refresh_icon = orion_refresh_icon_new(12);
        gtk_widget_set_halign(m_pull_refresh_icon, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(m_pull_refresh_icon, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(m_pull_refresh_icon, TRUE);
        gtk_widget_set_vexpand(m_pull_refresh_icon, TRUE);
        gtk_box_append(GTK_BOX(m_widgets.pull_refresh_pill), m_pull_refresh_icon);
    }

    if (m_widgets.window && GTK_IS_WINDOW(m_widgets.window)) {
        m_window_active_handler_id = g_signal_connect(
            m_widgets.window, "notify::is-active", G_CALLBACK(on_window_active_notify), this);

        // Three-finger vertical swipe anywhere on the window switches tabs with live morphing pill
        // (strictly vertical-dominant so 3-finger horizontal Hyprland/compositor swipes are untouched)
        GtkEventController* three_finger_ctrl = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(three_finger_ctrl, GTK_PHASE_CAPTURE);
        g_signal_connect(three_finger_ctrl, "event", G_CALLBACK(on_three_finger_swipe_event), this);
        gtk_widget_add_controller(GTK_WIDGET(m_widgets.window), three_finger_ctrl);
    }
    if (AdwStyleManager* style_mgr = adw_style_manager_get_default()) {
        m_style_dark_handler_id = g_signal_connect(
            style_mgr, "notify::dark", G_CALLBACK(on_style_dark_notify), this);
    }

    hide_swipe_pills();
    hide_pull_refresh_pill();
}

TrackpadGestures::~TrackpadGestures()
{
    dispose();
}

void TrackpadGestures::dispose()
{
    if (m_disposed) return;
    m_disposed = true;

    m_alive.reset();

    stop_pill_animation();
    cancel_active_pinch();
    reset_rubberband_immediately();
    reset_three_finger_swipe_immediately();
    clear_inactivity_timer();

    if (m_zoom_hud_timer_id) {
        g_source_remove(m_zoom_hud_timer_id);
        m_zoom_hud_timer_id = 0;
    }

    if (m_probe_cancellable) {
        g_cancellable_cancel(m_probe_cancellable);
        g_clear_object(&m_probe_cancellable);
    }

    if (m_window_active_handler_id != 0 && m_widgets.window &&
        g_signal_handler_is_connected(m_widgets.window, m_window_active_handler_id)) {
        g_signal_handler_disconnect(m_widgets.window, m_window_active_handler_id);
    }
    m_window_active_handler_id = 0;

    if (m_style_dark_handler_id != 0) {
        if (AdwStyleManager* style_mgr = adw_style_manager_get_default();
            style_mgr && g_signal_handler_is_connected(style_mgr, m_style_dark_handler_id)) {
            g_signal_handler_disconnect(style_mgr, m_style_dark_handler_id);
        }
    }
    m_style_dark_handler_id = 0;

    disconnect_observed_webview();
    reset_rubberband_immediately();
    if (m_widgets.liquid_glass_view) {
        orion_liquid_glass_view_set_pinch_scale(m_widgets.liquid_glass_view, 1.0);
        orion_liquid_glass_view_set_overscroll_edge_backgrounds(
            m_widgets.liquid_glass_view, nullptr, nullptr, nullptr);
        orion_liquid_glass_view_set_bar_background(m_widgets.liquid_glass_view, nullptr);
    }
    g_weak_ref_clear(&m_observed_webview_ref);
    g_weak_ref_clear(&m_pinch_target_page_ref);
}

void TrackpadGestures::disconnect_observed_webview()
{
    GObject* obj = G_OBJECT(g_weak_ref_get(&m_observed_webview_ref));
    if (obj) {
        if (m_observed_mag_handler_id && g_signal_handler_is_connected(obj, m_observed_mag_handler_id)) {
            g_signal_handler_disconnect(obj, m_observed_mag_handler_id);
        }
        if (m_observed_load_changed_id && g_signal_handler_is_connected(obj, m_observed_load_changed_id)) {
            g_signal_handler_disconnect(obj, m_observed_load_changed_id);
        }
        g_object_unref(obj);
    }
    m_observed_mag_handler_id = 0;
    m_observed_load_changed_id = 0;
    m_passive_edge_valid = false;
    m_passive_at_top = false;
    m_passive_at_bottom = false;
    m_passive_y_blocked = false;
    g_weak_ref_set(&m_observed_webview_ref, nullptr);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void TrackpadGestures::update_passive_edge_state(
    WebKitWebView* webview, bool at_top, bool at_bottom, bool y_blocked)
{
    if (m_disposed || !webview) return;

    GObject* observed = G_OBJECT(g_weak_ref_get(&m_observed_webview_ref));
    if (observed != G_OBJECT(webview)) {
        if (observed) g_object_unref(observed);
        sync_active_webview();
        observed = G_OBJECT(g_weak_ref_get(&m_observed_webview_ref));
        if (observed != G_OBJECT(webview)) {
            if (observed) g_object_unref(observed);
            return;
        }
    }
    if (observed) g_object_unref(observed);

    const bool hit_top_now = at_top && (!m_passive_edge_valid || !m_passive_at_top);
    const bool hit_bottom_now = at_bottom && (!m_passive_edge_valid || !m_passive_at_bottom);
    m_passive_edge_valid = true;
    m_passive_at_top = at_top;
    m_passive_at_bottom = at_bottom;
    m_passive_y_blocked = y_blocked;

    // Keep live edge state accurate both when hitting an edge and when scrolling away from one.
    if (hit_top_now && !y_blocked) {
        m_probe_can_scroll_up = false;
        m_probe_overscroll_y_blocked = false;
        m_probe_ready = true;
    } else if (!at_top && !m_rubber_active) {
        m_probe_can_scroll_up = true;
    }
    if (hit_bottom_now && !y_blocked) {
        m_probe_can_scroll_down = false;
        m_probe_overscroll_y_blocked = false;
        m_probe_ready = true;
    } else if (!at_bottom && !m_rubber_active) {
        m_probe_can_scroll_down = true;
    }
    if (y_blocked) {
        m_probe_overscroll_y_blocked = true;
    }
}
#endif

void TrackpadGestures::sync_active_webview()
{
    if (m_disposed || !m_widgets.window) return;

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* target_wv = nullptr;
    OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window);
    if (content && !orion_webview_tab_content_is_on_custom_widget(content)) {
        target_wv = orion_webview_tab_content_get_displayed_webview(content);
    }

    GObject* prev_obj = G_OBJECT(g_weak_ref_get(&m_observed_webview_ref));
    if (prev_obj == G_OBJECT(target_wv)) {
        if (prev_obj) {
            g_object_unref(prev_obj);
        } else if (m_widgets.liquid_glass_view) {
            orion_liquid_glass_view_set_bar_background(m_widgets.liquid_glass_view, nullptr);
            orion_liquid_glass_view_set_overscroll_edge_backgrounds(
                m_widgets.liquid_glass_view, nullptr, nullptr, nullptr);
        }
        return;
    }
    if (prev_obj) g_object_unref(prev_obj);

    disconnect_observed_webview();
    reset_rubberband_immediately();

    if (target_wv) {
        g_weak_ref_set(&m_observed_webview_ref, target_wv);
#if WEBKIT_CHECK_VERSION(2, 54, 0)
        m_observed_mag_handler_id = g_signal_connect(
            target_wv,
            "notify::magnification",
            G_CALLBACK(on_webview_magnification_notify),
            this
        );
#endif
        m_observed_load_changed_id = g_signal_connect(
            target_wv,
            "load-changed",
            G_CALLBACK(on_webview_load_changed),
            this
        );
        if (m_widgets.liquid_glass_view) {
            GdkRGBA top_bg{}, bottom_bg{}, side_bg{};
            if (ORION_IS_WEBKIT_WEBVIEW(target_wv) &&
                orion_webkit_webview_get_last_edge_backgrounds(
                    ORION_WEBKIT_WEBVIEW(target_wv), &top_bg, &bottom_bg, &side_bg)) {
                orion_liquid_glass_view_set_bar_background(m_widgets.liquid_glass_view, &top_bg);
                orion_liquid_glass_view_set_overscroll_edge_backgrounds(
                    m_widgets.liquid_glass_view, &top_bg, &bottom_bg, &side_bg);
            } else {
                orion_liquid_glass_view_set_bar_background(m_widgets.liquid_glass_view, nullptr);
                orion_liquid_glass_view_set_overscroll_edge_backgrounds(
                    m_widgets.liquid_glass_view, nullptr, nullptr, nullptr);
            }
        }
    } else if (m_widgets.liquid_glass_view) {
        orion_liquid_glass_view_set_bar_background(m_widgets.liquid_glass_view, nullptr);
        orion_liquid_glass_view_set_overscroll_edge_backgrounds(
            m_widgets.liquid_glass_view, nullptr, nullptr, nullptr);
    }
#endif
}

void TrackpadGestures::on_window_active_notify(GObject* obj, GParamSpec* /*pspec*/, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || !obj || !GTK_IS_WINDOW(obj)) return;
    if (!gtk_window_is_active(GTK_WINDOW(obj))) {
        self->cancel_active_swipe();
        self->cancel_active_pinch();
        self->reset_three_finger_swipe_immediately();
    }
    if (self->m_widgets.liquid_glass_view) {
        gtk_widget_queue_draw(GTK_WIDGET(self->m_widgets.liquid_glass_view));
    }
}

void TrackpadGestures::on_style_dark_notify(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed) return;
    if (self->m_widgets.liquid_glass_view) {
        gtk_widget_queue_draw(GTK_WIDGET(self->m_widgets.liquid_glass_view));
    }
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void TrackpadGestures::on_webview_load_changed(GObject* /*obj*/, int load_event, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed) return;
    if (load_event == WEBKIT_LOAD_STARTED || load_event == WEBKIT_LOAD_COMMITTED) {
        self->m_passive_edge_valid = false;
        self->m_passive_at_top = false;
        self->m_passive_at_bottom = false;
        self->m_passive_y_blocked = false;
    }
}
#endif

void TrackpadGestures::cancel_active_swipe()
{
    if (m_disposed) return;

    m_swipe_state = SwipeState::Idle;
    m_pending_nav_dir = 0;
    m_accum_dx = 0.0;
    m_accum_dy = 0.0;
    m_swipe_raw_distance = 0.0;
    m_swipe_reverse_accum = 0.0;
    ++m_probe_generation;
    m_initial_probe_generation = 0;
    if (m_probe_cancellable) {
        g_cancellable_cancel(m_probe_cancellable);
        g_clear_object(&m_probe_cancellable);
    }
    m_probe_in_flight = false;
    clear_inactivity_timer();
    stop_pill_animation();
    hide_swipe_pills();
    reset_rubberband_immediately();
}

void TrackpadGestures::show_zoom_hud(int64_t zoom_percent)
{
    if (m_disposed || !m_widgets.zoom_hud_revealer || !m_widgets.zoom_hud_label) return;

    std::string text = std::to_string(zoom_percent) + "%";
    gtk_label_set_text(m_widgets.zoom_hud_label, text.c_str());

    gtk_revealer_set_transition_duration(m_widgets.zoom_hud_revealer, 100);
    gtk_revealer_set_reveal_child(m_widgets.zoom_hud_revealer, TRUE);

    if (m_zoom_hud_timer_id) {
        g_source_remove(m_zoom_hud_timer_id);
        m_zoom_hud_timer_id = 0;
    }
    m_zoom_hud_timer_id = g_timeout_add(kZoomHudHideDelayMs, on_zoom_hud_hide_timeout, this);
}

gboolean TrackpadGestures::on_zoom_hud_hide_timeout(gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    self->m_zoom_hud_timer_id = 0;
    if (!self->m_disposed && self->m_widgets.zoom_hud_revealer) {
        gtk_revealer_set_transition_duration(self->m_widgets.zoom_hud_revealer, 260);
        gtk_revealer_set_reveal_child(self->m_widgets.zoom_hud_revealer, FALSE);
    }
    return G_SOURCE_REMOVE;
}

gboolean TrackpadGestures::get_overlay_child_position(
    GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation)
{
    if (!widget ||
        (widget != m_widgets.swipe_back_pill &&
         widget != m_widgets.swipe_forward_pill &&
         widget != m_widgets.pull_refresh_pill &&
         widget != GTK_WIDGET(m_widgets.zoom_hud_revealer))) {
        return FALSE;
    }

    int overlay_w = gtk_widget_get_width(GTK_WIDGET(overlay));
    int overlay_h = gtk_widget_get_height(GTK_WIDGET(overlay));

    int min_w = 0, nat_w = 0, min_h = 0, nat_h = 0;
    gtk_widget_measure(widget, GTK_ORIENTATION_HORIZONTAL, -1, &min_w, &nat_w, nullptr, nullptr);
    gtk_widget_measure(widget, GTK_ORIENTATION_VERTICAL, -1, &min_h, &nat_h, nullptr, nullptr);
    int pill_w = nat_w > 0 ? nat_w : kSwipePillFallbackSizePx;
    int pill_h = nat_h > 0 ? nat_h : kSwipePillFallbackSizePx;

    allocation->width = pill_w;
    allocation->height = pill_h;

    if (widget == GTK_WIDGET(m_widgets.zoom_hud_revealer)) {
        const int bar_h = (m_widgets.liquid_glass_view &&
                           orion_liquid_glass_view_get_extend_content_to_top_edge(m_widgets.liquid_glass_view))
            ? static_cast<int>(std::lround(
                  orion_liquid_glass_view_get_visible_top_bar_height(m_widgets.liquid_glass_view)))
            : 0;
        allocation->x = std::max(0, overlay_w - pill_w - 14);
        allocation->y = bar_h + 10;
        return TRUE;
    }

    if (widget == m_widgets.pull_refresh_pill) {
        // Pinned cleanly below the floating toolbar pills with fixed padding, never sliding
        // down with the webpage while pulling down.
        const int bar_h = (m_widgets.liquid_glass_view &&
                           orion_liquid_glass_view_get_extend_content_to_top_edge(m_widgets.liquid_glass_view))
            ? static_cast<int>(std::lround(
                  orion_liquid_glass_view_get_visible_top_bar_height(m_widgets.liquid_glass_view)))
            : 0;
        allocation->x = std::max(0, (overlay_w - pill_w) / 2);
        allocation->y = bar_h + kPullRefreshTopPaddingPx;
        return TRUE;
    }

    allocation->y = std::max(0, (overlay_h - pill_h) / 2);

    // Always anchor side-swipe pills with clean edge padding (zero clipping at gesture start);
    // extra centering drift when pulled wide is applied GPU-only via orion-pill-tx (zero re-layout!).
    if (widget == m_widgets.swipe_back_pill) {
        allocation->x = kSwipePillEdgePaddingPx;
    } else {
        allocation->x = std::max(0, overlay_w - pill_w - kSwipePillEdgePaddingPx);
    }
    return TRUE;
}

bool TrackpadGestures::can_handle_page_gesture() const
{
    if (m_disposed || !m_widgets.window) return false;
    if (m_widgets.tab_overview && adw_tab_overview_get_open(m_widgets.tab_overview)) return false;
    if (m_widgets.tab_switcher && gtk_widget_get_visible(m_widgets.tab_switcher)) return false;
    if (main_window_is_command_bar_open(m_widgets.window)) return false;
    return main_window_get_webview_tab_view(m_widgets.window) != nullptr;
}

bool TrackpadGestures::is_touchpad_scroll_event(GtkEventController* ctrl) const
{
    GdkEvent* ev = gtk_event_controller_get_current_event(ctrl);
    if (!ev || gdk_event_get_event_type(ev) != GDK_SCROLL) return false;
    if (gdk_scroll_event_get_direction(ev) != GDK_SCROLL_SMOOTH) return false;
    if (gdk_scroll_event_get_unit(ev) != GDK_SCROLL_UNIT_SURFACE) return false;

    GdkModifierType mods = gdk_event_get_modifier_state(ev);
    if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) return false;
    return true;
}

void TrackpadGestures::on_motion(
    GtkEventControllerMotion* /*ctrl*/, gdouble x, gdouble y, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed) return;
    self->m_cursor_x = x;
    self->m_cursor_y = y;
    self->m_has_cursor_pos = true;
}

void TrackpadGestures::on_overview_motion(
    GtkEventControllerMotion* /*ctrl*/, gdouble x, gdouble y, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed) return;
    self->m_overview_cursor_x = x;
    self->m_overview_cursor_y = y;
    self->m_has_overview_cursor_pos = true;
}

void TrackpadGestures::on_scroll_begin(GtkEventControllerScroll* ctrl, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed) return;

    GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
    if (ev && gdk_event_get_event_type(ev) == GDK_SCROLL) {
        if (gdk_scroll_event_get_unit(ev) == GDK_SCROLL_UNIT_WHEEL) return;
        GdkModifierType mods = gdk_event_get_modifier_state(ev);
        if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) return;
    }

    self->begin_scroll_gesture(self->m_cursor_x, self->m_cursor_y, self->m_has_cursor_pos);
}

void TrackpadGestures::begin_scroll_gesture(double widget_x, double widget_y, bool has_pos)
{
    if (!can_handle_page_gesture() || m_pinch_active) {
        m_swipe_state = SwipeState::LockedScroll;
        return;
    }

    sync_active_webview();

    // If a committed horizontal swipe navigation is waiting for its FadeOut slide to finish
    // when the user immediately starts a new gesture, flush the navigation instead of dropping it.
    if (m_pending_nav_dir != 0) {
        stop_pill_animation();
        hide_swipe_pills();
        execute_pending_navigation();
    }

    // If the user catches a rubberband spring mid-bounce, seamlessly hand control back to fingers.
    // Preserve pull-to-refresh eligibility if we are catching a top-edge pull that already started at scrollTop==0.
    m_rubber_speculative = false;
    bool caught_refresh_eligible_spring = false;
    if (m_rubber_tick_id != 0 && std::abs(m_rubber_y) > kRubberSettleEpsPx) {
        caught_refresh_eligible_spring = (m_rubber_y > 0.0 && m_rubber_spring_allow_refresh);
        stop_rubber_spring();
        m_rubber_active = true;
        m_rubber_edge_sign = (m_rubber_y >= 0.0) ? 1 : -1;
        m_rubber_raw_y = inverse_apple_rubberband(m_rubber_y, viewport_height());
    } else if (m_rubber_tick_id != 0) {
        stop_rubber_spring();
        apply_rubber_offset(0.0);
    }
    m_rubber_spring_allow_refresh = false;
    m_scrolled_down_from_top_px = 0.0;

    m_last_scroll_vel_y = 0.0;
    m_last_scroll_event_us = 0;

    OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(m_widgets.window);
    OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window);
    if (!tab_view || !content) {
        m_swipe_state = SwipeState::LockedScroll;
        return;
    }

    bool can_horizontal_swipe =
        orion_webview_tab_view_can_go_back(tab_view) ||
        orion_webview_tab_view_can_go_forward(tab_view);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (!orion_webview_tab_content_is_on_custom_widget(content)) {
        WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(content);
        // Disable horizontal history swipe while pinch-magnified (panning takes priority, like macOS Safari)
        if (wv && get_webview_magnification(wv) > kMagnificationActiveThreshold) {
            can_horizontal_swipe = false;
        }
    }
#endif

    m_swipe_state = (can_horizontal_swipe && !m_rubber_active) ? SwipeState::Probing : SwipeState::LockedScroll;
    m_accum_dx = 0.0;
    m_accum_dy = 0.0;
    m_swipe_raw_distance = 0.0;
    m_swipe_reverse_accum = 0.0;
    m_last_swipe_vel_x = 0.0;
    m_gesture_start_us = g_get_monotonic_time();
    m_last_swipe_event_us = 0;

    double px = has_pos ? widget_x : (m_widgets.page_tabview_box ? gtk_widget_get_width(m_widgets.page_tabview_box) * 0.5 : 0.0);
    double py = has_pos ? widget_y : (m_widgets.page_tabview_box ? gtk_widget_get_height(m_widgets.page_tabview_box) * 0.5 : 0.0);

    // Seed vertical edge state immediately from the warm passive page observer so Frame 1
    // of a pull-down at scrollTop==0 or pull-up at bottom engages rubberband with 0ms latency,
    // while the cursor-targeted probe still verifies nested scrollers & horizontal scrollability.
    m_horiz_probe_ready = false;
    m_pull_refresh_eligible = false;
    m_pull_refresh_probe_pending = false;
    const bool allow_refresh_start = (!m_rubber_active || caught_refresh_eligible_spring);
    const bool seeded_from_passive =
        !orion_webview_tab_content_is_on_custom_widget(content) && m_passive_edge_valid;
    if (seeded_from_passive) {
        m_probe_can_scroll_up = !m_passive_at_top;
        m_probe_can_scroll_down = !m_passive_at_bottom;
        m_probe_overscroll_y_blocked = m_passive_y_blocked;
        m_probe_can_scroll_left = false;
        m_probe_can_scroll_right = false;
        m_probe_overscroll_blocked = false;
        m_probe_ready = true;
        // Allow pull-to-refresh when the gesture deliberately begins at scrollTop==0
        // (or catches a top-edge pull spring that began at scrollTop==0), never when
        // scrolling up from mid-page into the top edge or catching a deceleration bounce.
        m_pull_refresh_eligible = allow_refresh_start && !m_probe_can_scroll_up && !m_probe_overscroll_y_blocked;
    } else if (allow_refresh_start) {
        m_pull_refresh_probe_pending = true;
    }

    start_scroll_edge_probe(px, py, !seeded_from_passive);
    m_initial_probe_generation = m_probe_generation;
    arm_inactivity_timer();
}

void TrackpadGestures::start_scroll_edge_probe(double widget_x, double widget_y, bool reset_ready)
{
    ++m_probe_generation;
    m_last_probe_us = g_get_monotonic_time();
    if (reset_ready) {
        m_probe_ready = false;
        m_horiz_probe_ready = false;
        m_probe_can_scroll_left = false;
        m_probe_can_scroll_right = false;
        m_probe_overscroll_blocked = false;
        m_probe_can_scroll_up = true;
        m_probe_can_scroll_down = true;
        m_probe_overscroll_y_blocked = false;
    }

    if (m_probe_cancellable) {
        g_cancellable_cancel(m_probe_cancellable);
        g_clear_object(&m_probe_cancellable);
    }
    m_probe_in_flight = false;

    OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window);
    if (!content) {
        m_probe_ready = true;
        m_horiz_probe_ready = true;
        m_probe_overscroll_y_blocked = true;
        return;
    }

    // Custom GTK widgets (e.g. Orion Start Page) have no horizontal page scroll;
    // let GTK handle their vertical scroll container directly.
    if (orion_webview_tab_content_is_on_custom_widget(content)) {
        m_probe_ready = true;
        m_horiz_probe_ready = true;
        m_probe_can_scroll_left = false;
        m_probe_can_scroll_right = false;
        m_probe_overscroll_blocked = false;
        m_probe_overscroll_y_blocked = true;
        return;
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(content);
    if (!wv) {
        m_probe_ready = true;
        m_horiz_probe_ready = true;
        m_probe_overscroll_y_blocked = true;
        return;
    }

    double zoom = webkit_web_view_get_zoom_level(wv);
    if (zoom < 0.1) zoom = 1.0;
    double css_x = widget_x / zoom;
    double css_y = widget_y / zoom;

    char script[3200];
    std::snprintf(
        script,
        sizeof(script),
        "((x,y)=>{"
        "try{"
        "const vw=window.innerWidth||0,vh=window.innerHeight||0;"
        "const cx=Math.max(0,Math.min(vw-1,x)),cy=Math.max(0,Math.min(vh-1,y));"
        "let l=false,r=false,bx=false,u=false,dn=false,by=false;"
        "const chkX=(cs,el,isRoot)=>{if(!cs)return;const o=cs.overscrollBehaviorX||cs.overscrollBehavior||'';"
        "if(isRoot){if(o==='none')bx=true;}"
        "else if((o==='none'||o==='contain')&&el&&(el.scrollWidth-el.clientWidth)>1){bx=true;}};"
        "const root=document.scrollingElement||document.documentElement;"
        "if(document.documentElement)chkX(getComputedStyle(document.documentElement),document.documentElement,true);"
        "if(document.body)chkX(getComputedStyle(document.body),document.body,true);"
        "const vv=window.visualViewport;"
        "if(vv&&vv.scale>1.01){"
        "if(vv.offsetLeft>1)l=true;"
        "const cw=document.documentElement?document.documentElement.clientWidth:vw;"
        "if(vv.offsetLeft+vv.width<cw-1)r=true;"
        "if(vv.offsetTop>1)u=true;"
        "const ch=document.documentElement?document.documentElement.clientHeight:vh;"
        "if(vv.offsetTop+vv.height<ch-1)dn=true;"
        "}"
        "const chkScrollX=(el,cs)=>{"
        "const ms=el.scrollWidth-el.clientWidth;"
        "if(ms<=1)return;"
        "const sl=el.scrollLeft;"
        "if(cs&&cs.direction==='rtl'){if(sl>-(ms-1))l=true;if(sl<-1)r=true;}"
        "else{if(sl>1)l=true;if(sl<ms-1)r=true;}"
        "};"
        "const chkScrollY=(el)=>{"
        "const ms=el.scrollHeight-el.clientHeight;"
        "if(ms<=1)return;"
        "const st=el.scrollTop;"
        "if(st>1)u=true;"
        "if(st<ms-1)dn=true;"
        "};"
        "let el=document.elementFromPoint(cx,cy);"
        "while(el&&el.shadowRoot){const inn=el.shadowRoot.elementFromPoint(cx,cy);if(!inn||inn===el)break;el=inn;}"
        "let d=0;"
        "while(el&&d++<64){"
        "const cs=getComputedStyle(el);"
        "const ox=cs.overflowX,oy=cs.overflowY;"
        "const isRoot=(el===root||el===document.documentElement||el===document.body);"
        "chkX(cs,el,isRoot);"
        "if(cs.touchAction==='none'){bx=true;by=true;}"
        "const canOx=isRoot?(ox!=='hidden'&&ox!=='clip'):(ox==='auto'||ox==='scroll'||ox==='overlay');"
        "const canOy=isRoot?(oy!=='hidden'&&oy!=='clip'):(oy==='auto'||oy==='scroll'||oy==='overlay');"
        "if(canOx)chkScrollX(el,cs);"
        "if(canOy)chkScrollY(el);"
        "if(el.parentElement)el=el.parentElement;"
        "else{const rn=el.getRootNode?el.getRootNode():null;el=(rn&&rn.host)?rn.host:null;}"
        "}"
        "if(root){const rcs=getComputedStyle(root);chkScrollX(root,rcs);chkScrollY(root);}"
        "const parseBg=(node)=>{"
        "if(!node)return null;"
        "const bg=getComputedStyle(node).backgroundColor||'';"
        "const m=bg.match(/rgba?\\((\\d+),\\s*(\\d+),\\s*(\\d+)(?:,\\s*([\\d.]+))?\\)/);"
        "if(!m)return null;"
        "const a=m[4]!==undefined?parseFloat(m[4]):1;"
        "return a>0.05?[+m[1],+m[2],+m[3]]:null;"
        "};"
        "let rgb=parseBg(document.body)||parseBg(document.documentElement);"
        "const hasBg=rgb!==null;"
        "if(!rgb)rgb=[0,0,0];"
        "const mask=(l?1:0)|(r?2:0)|(bx?4:0)|(u?8:0)|(dn?16:0)|(by?32:0)|(hasBg?64:0);"
        "return mask+(rgb[0]*256)+(rgb[1]*65536)+(rgb[2]*16777216);"
        "}catch(_){return 0;}"
        "})(%.1f,%.1f)",
        css_x,
        css_y
    );

    m_probe_cancellable = g_cancellable_new();
    m_probe_in_flight = true;
    auto* ctx = new ProbeContext{
        .alive = m_alive,
        .self = this,
        .generation = m_probe_generation,
    };

    webkit_web_view_evaluate_javascript(
        wv,
        script,
        -1,
        kGestureProbeWorld,
        nullptr,
        m_probe_cancellable,
        on_scroll_edge_probe_finished,
        ctx
    );
#else
    m_probe_ready = true;
    m_horiz_probe_ready = true;
    m_probe_overscroll_y_blocked = true;
#endif
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void TrackpadGestures::on_scroll_edge_probe_finished(
    GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    std::unique_ptr<ProbeContext> ctx(static_cast<ProbeContext*>(user_data));

    GError* error = nullptr;
    JSCValue* value = webkit_web_view_evaluate_javascript_finish(
        WEBKIT_WEB_VIEW(source_object), res, &error);

    uint64_t packed = 0;
    bool ok = false;
    if (error) {
        g_clear_error(&error);
    } else if (value) {
        if (jsc_value_is_number(value)) {
            double raw_num = jsc_value_to_double(value);
            if (raw_num >= 0.0) {
                packed = static_cast<uint64_t>(raw_num);
                ok = true;
            }
        }
        g_object_unref(value);
    }

    auto alive = ctx->alive.lock();
    if (!alive) return;

    TrackpadGestures* self = ctx->self;
    if (self->m_disposed || ctx->generation != self->m_probe_generation) return;

    self->m_probe_in_flight = false;
    if (ok) {
        int mask = static_cast<int>(packed & 0x7Fu);
        self->m_probe_can_scroll_left = (mask & 1) != 0;
        self->m_probe_can_scroll_right = (mask & 2) != 0;
        self->m_probe_overscroll_blocked = (mask & 4) != 0;
        self->m_probe_can_scroll_up = (mask & 8) != 0;
        self->m_probe_can_scroll_down = (mask & 16) != 0;
        self->m_probe_overscroll_y_blocked = (mask & 32) != 0;
        if ((mask & 64) != 0) {
            GdkRGBA fallback_bg{
                static_cast<float>((packed >> 8) & 0xFFu) / 255.0f,
                static_cast<float>((packed >> 16) & 0xFFu) / 255.0f,
                static_cast<float>((packed >> 24) & 0xFFu) / 255.0f,
                1.0f,
            };
            GdkRGBA edge_t{}, edge_b{}, edge_s{};
            const bool have_cached_edges =
                ORION_IS_WEBKIT_WEBVIEW(source_object) &&
                orion_webkit_webview_get_last_edge_backgrounds(
                    ORION_WEBKIT_WEBVIEW(source_object), &edge_t, &edge_b, &edge_s);
            if (!have_cached_edges) {
                if (self->m_widgets.liquid_glass_view) {
                    orion_liquid_glass_view_set_overscroll_background(
                        self->m_widgets.liquid_glass_view, &fallback_bg);
                }
                webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(source_object), &fallback_bg);
            }
        }
    } else {
        // On a freshly loading/error page where JS cannot run, allow safe edge navigation
        // but stay conservative about vertical rubberbanding.
        self->m_probe_can_scroll_left = false;
        self->m_probe_can_scroll_right = false;
        self->m_probe_overscroll_blocked = false;
        self->m_probe_can_scroll_up = true;
        self->m_probe_can_scroll_down = true;
        self->m_probe_overscroll_y_blocked = true;
    }
    self->m_probe_ready = true;
    self->m_horiz_probe_ready = true;
    const bool is_initial_probe = (ctx->generation == self->m_initial_probe_generation);
    if (self->m_pull_refresh_probe_pending) {
        self->m_pull_refresh_probe_pending = false;
        self->m_pull_refresh_eligible =
            !self->m_probe_can_scroll_up && !self->m_probe_overscroll_y_blocked;
    } else if (self->m_probe_overscroll_y_blocked ||
               (is_initial_probe && self->m_probe_can_scroll_up)) {
        // Only the gesture's initial cursor-targeted probe disqualifies pull-to-refresh when
        // starting over a scrolled document/nested container; later mid-gesture re-probes after
        // reversing back to 0 (with tiny downward overshoot) must not permanently kill the spinner.
        self->m_pull_refresh_eligible = false;
    }

    // If we speculatively entered vertical rubberband from passive document edge state
    // and the cursor-targeted probe discovers a nested scrollable container (or y_blocked),
    // smoothly release rubberband so the nested scroller works cleanly.
    if (self->m_rubber_active && self->m_rubber_speculative) {
        const bool invalid_top = (self->m_rubber_edge_sign > 0 && self->m_probe_can_scroll_up);
        const bool invalid_bottom = (self->m_rubber_edge_sign < 0 && self->m_probe_can_scroll_down);
        self->m_rubber_speculative = false;
        if (self->m_probe_overscroll_y_blocked || invalid_top || invalid_bottom) {
            self->m_rubber_active = false;
            self->m_rubber_edge_sign = 0;
            self->m_rubber_raw_y = 0.0;
            self->hide_pull_refresh_pill();
            if (std::abs(self->m_rubber_y) > 2.0) {
                self->start_rubber_spring(0.0);
            } else {
                self->reset_rubberband_immediately();
            }
        }
    }

    // If the user is already actively swiping horizontally while we were waiting
    // on the WebProcess JS probe, immediately engage the edge swipe pill now!
    if (self->m_swipe_state == SwipeState::Probing) {
        self->try_enter_horizontal_swipe();
    }
}
#endif

bool TrackpadGestures::try_enter_horizontal_swipe()
{
    if (m_swipe_state != SwipeState::Probing) {
        return false;
    }

    double abs_dx = std::abs(m_accum_dx);
    double abs_dy = std::abs(m_accum_dy);
    if (abs_dx < kSwipeDeadzonePx || abs_dx < kSwipeHorizontalRatio * abs_dy) {
        return false;
    }

    if (!m_horiz_probe_ready) {
        gint64 elapsed = g_get_monotonic_time() - m_gesture_start_us;
        if (elapsed < kSwipeProbeFailOpenUs) {
            return false;
        }
        // Page JS is busy or still loading: fail open so history navigation stays responsive
        m_probe_can_scroll_left = false;
        m_probe_can_scroll_right = false;
        m_probe_overscroll_blocked = false;
        m_horiz_probe_ready = true;
    }

    if (m_probe_overscroll_blocked) {
        m_swipe_state = SwipeState::LockedScroll;
        return false;
    }

    OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(m_widgets.window);
    if (!tab_view) {
        m_swipe_state = SwipeState::LockedScroll;
        return false;
    }

    bool want_back = (m_accum_dx < 0.0);
    if (want_back) {
        if (m_probe_can_scroll_left || !orion_webview_tab_view_can_go_back(tab_view)) {
            m_swipe_state = SwipeState::LockedScroll;
            return false;
        }
        m_swipe_state = SwipeState::SwipingBack;
        m_pill_is_back = true;
    } else {
        if (m_probe_can_scroll_right || !orion_webview_tab_view_can_go_forward(tab_view)) {
            m_swipe_state = SwipeState::LockedScroll;
            return false;
        }
        m_swipe_state = SwipeState::SwipingForward;
        m_pill_is_back = false;
    }

    stop_pill_animation();
    m_swipe_raw_distance = std::max(0.0, abs_dx - kSwipeDeadzonePx);
    m_swipe_reverse_accum = 0.0;
    m_last_swipe_event_us = g_get_monotonic_time();
    update_swipe_visuals();
    return true;
}

double TrackpadGestures::viewport_height() const
{
    if (m_widgets.liquid_glass_view) {
        int h = gtk_widget_get_height(GTK_WIDGET(m_widgets.liquid_glass_view));
        if (h > 0) return static_cast<double>(h);
    }
    if (m_widgets.page_tabview_box) {
        int h = gtk_widget_get_height(m_widgets.page_tabview_box);
        if (h > 0) return static_cast<double>(h);
    }
    return 800.0;
}

void TrackpadGestures::apply_overscroll_offsets()
{
    if (m_widgets.liquid_glass_view) {
        orion_liquid_glass_view_set_overscroll_offset(
            m_widgets.liquid_glass_view, m_swipe_page_offset_x, m_rubber_y);
    }
}

void TrackpadGestures::apply_rubber_offset(double offset_y)
{
    m_rubber_y = offset_y;
    apply_overscroll_offsets();
    update_pull_refresh_visuals();
}

void TrackpadGestures::hide_pull_refresh_pill()
{
    m_pull_refresh_active = false;
    m_pull_refresh_armed = false;
    m_refresh_spin_out = false;
    m_refresh_angle_deg = 0.0;
    m_refresh_spin_vel_deg = 0.0;
    if (m_pull_refresh_icon) {
        orion_refresh_icon_set_angle(m_pull_refresh_icon, 0.0);
    }
    if (m_widgets.pull_refresh_pill) {
        set_pill_scale(m_widgets.pull_refresh_pill, 1.0);
        gtk_widget_remove_css_class(m_widgets.pull_refresh_pill, "armed");
        gtk_widget_set_opacity(m_widgets.pull_refresh_pill, 0.0);
        gtk_widget_set_visible(m_widgets.pull_refresh_pill, FALSE);
    }
}

void TrackpadGestures::update_pull_refresh_visuals()
{
    GtkWidget* pill = m_widgets.pull_refresh_pill;
    if (!pill) return;

    // Only track pull-to-refresh when a gesture deliberately started at scrollTop==0
    // and is actively pulling down past the reveal threshold (never on mid-page scroll-to-top
    // overshoot or momentum deceleration bounces).
    if (m_rubber_active && m_rubber_edge_sign == 1 && m_pull_refresh_eligible) {
        if (m_rubber_y > kPullRefreshRevealStartPx) {
            m_pull_refresh_active = true;
        }
        m_refresh_spin_out = false;
        m_refresh_angle_deg = compute_pull_refresh_angle(m_rubber_y);
    }

    if (!m_pull_refresh_active || m_rubber_y <= kPullRefreshRevealStartPx) {
        if (!m_rubber_active && m_rubber_y <= kRubberSettleEpsPx) {
            hide_pull_refresh_pill();
        } else {
            m_pull_refresh_armed = false;
            set_pill_scale(pill, kGesturePillMinScale);
            gtk_widget_remove_css_class(pill, "armed");
            gtk_widget_set_opacity(pill, 0.0);
            if (gtk_widget_get_visible(pill)) {
                gtk_widget_set_visible(pill, FALSE);
                if (m_widgets.liquid_glass_view) {
                    gtk_widget_queue_draw(GTK_WIDGET(m_widgets.liquid_glass_view));
                }
            }
        }
        return;
    }

    const double span = std::max(1.0, kPullRefreshThresholdPx - kPullRefreshRevealStartPx);
    const double progress = std::clamp((m_rubber_y - kPullRefreshRevealStartPx) / span, 0.0, 1.0);
    const double opacity = std::clamp(progress * 1.65, 0.0, 1.0);
    gtk_widget_set_opacity(pill, opacity);

    if (m_pull_refresh_icon) {
        orion_refresh_icon_set_angle(m_pull_refresh_icon, m_refresh_angle_deg);
    }

    if (m_rubber_active && m_rubber_edge_sign == 1 && m_pull_refresh_eligible) {
        const bool armed = (m_rubber_y >= kPullRefreshThresholdPx);
        m_pull_refresh_armed = armed;
        if (armed) {
            gtk_widget_add_css_class(pill, "armed");
        } else {
            gtk_widget_remove_css_class(pill, "armed");
        }
    }

    const double scale = kGesturePillMinScale +
                         (1.0 - kGesturePillMinScale) * ease_out_cubic(progress) +
                         (m_pull_refresh_armed ? kGesturePillArmedBumpScale : 0.0);
    set_pill_scale(pill, scale);

    if (!gtk_widget_get_visible(pill)) {
        gtk_widget_set_visible(pill, TRUE);
    }
    if (m_widgets.page_content_overlay) {
        gtk_widget_queue_allocate(GTK_WIDGET(m_widgets.page_content_overlay));
    }
    if (m_widgets.liquid_glass_view) {
        gtk_widget_queue_draw(GTK_WIDGET(m_widgets.liquid_glass_view));
    }
}

void TrackpadGestures::stop_rubber_spring()
{
    if (m_rubber_tick_id) {
        GtkWidget* host = m_widgets.liquid_glass_view
            ? GTK_WIDGET(m_widgets.liquid_glass_view)
            : m_widgets.page_tabview_box;
        if (host) {
            gtk_widget_remove_tick_callback(host, m_rubber_tick_id);
        }
        m_rubber_tick_id = 0;
    }
    m_rubber_spring_last_us = 0;
}

void TrackpadGestures::reset_rubberband_immediately()
{
    stop_rubber_spring();
    m_rubber_active = false;
    m_rubber_speculative = false;
    m_rubber_edge_sign = 0;
    m_pull_refresh_eligible = false;
    m_pull_refresh_probe_pending = false;
    m_rubber_spring_allow_refresh = false;
    m_scrolled_down_from_top_px = 0.0;
    m_rubber_raw_y = 0.0;
    m_rubber_vel_y = 0.0;
    m_last_scroll_vel_y = 0.0;
    m_last_scroll_event_us = 0;
    hide_pull_refresh_pill();
    apply_rubber_offset(0.0);
}

void TrackpadGestures::start_rubber_spring(double initial_velocity_y)
{
    if (m_disposed || !m_widgets.liquid_glass_view) {
        apply_rubber_offset(0.0);
        return;
    }

    stop_rubber_spring();
    m_rubber_vel_y = initial_velocity_y;
    m_rubber_spring_last_us = 0;

    if (std::abs(m_rubber_y) < kRubberSettleEpsPx && std::abs(m_rubber_vel_y) < kRubberSettleVelEps) {
        apply_rubber_offset(0.0);
        m_rubber_vel_y = 0.0;
        return;
    }

    m_rubber_tick_id = gtk_widget_add_tick_callback(
        GTK_WIDGET(m_widgets.liquid_glass_view),
        on_rubber_spring_tick,
        this,
        nullptr
    );
}

gboolean TrackpadGestures::on_rubber_spring_tick(
    GtkWidget* /*widget*/, GdkFrameClock* frame_clock, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || self->m_rubber_active) {
        self->m_rubber_tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    const gint64 now = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->m_rubber_spring_last_us == 0) {
        self->m_rubber_spring_last_us = now;
        return G_SOURCE_CONTINUE;
    }

    double dt = static_cast<double>(now - self->m_rubber_spring_last_us) / 1e6;
    self->m_rubber_spring_last_us = now;
    dt = std::clamp(dt, 0.0005, 0.05);

    // Exact analytical step for a critically damped spring (zeta = 1.0):
    //   x(t) = (x0 + (v0 + w*x0)*t) * exp(-w*t)
    //   v(t) = (v0 - w*(v0 + w*x0)*t) * exp(-w*t)
    const double w = kRubberSpringOmega;
    const double x0 = self->m_rubber_y;
    const double v0 = self->m_rubber_vel_y;
    const double b = v0 + w * x0;
    const double decay = std::exp(-w * dt);

    double x1 = (x0 + b * dt) * decay;
    double v1 = (v0 - w * b * dt) * decay;

    x1 = std::clamp(x1, -kRubberbandMaxOffsetPx, kRubberbandMaxOffsetPx);

    if (std::abs(x1) < kRubberSettleEpsPx && std::abs(v1) < kRubberSettleVelEps) {
        self->m_rubber_vel_y = 0.0;
        self->m_rubber_spring_allow_refresh = false;
        self->m_rubber_spring_last_us = 0;
        self->m_rubber_tick_id = 0;
        self->apply_rubber_offset(0.0);
        return G_SOURCE_REMOVE;
    }

    if (self->m_pull_refresh_active) {
        if (self->m_refresh_spin_out) {
            self->m_refresh_angle_deg += self->m_refresh_spin_vel_deg * dt;
        } else {
            self->m_refresh_angle_deg = compute_pull_refresh_angle(std::max(0.0, x1));
        }
    }

    self->m_rubber_vel_y = v1;
    self->apply_rubber_offset(x1);
    return G_SOURCE_CONTINUE;
}

bool TrackpadGestures::handle_vertical_rubberband(double dx, double dy)
{
    if (!m_widgets.liquid_glass_view || !can_handle_page_gesture()) {
        return false;
    }

    // Track instantaneous vertical pull velocity (in visual +Y = pulling down)
    const gint64 now_us = g_get_monotonic_time();
    if (m_last_scroll_event_us > 0) {
        double dt = static_cast<double>(now_us - m_last_scroll_event_us) / 1e6;
        if (dt > 0.001 && dt < 0.08) {
            double inst_v = (-dy * kRubberbandCoeff) / dt;
            m_last_scroll_vel_y = m_last_scroll_vel_y * 0.55 + inst_v * 0.45;
        }
    }
    m_last_scroll_event_us = now_us;

    if (m_rubber_active) {
        m_rubber_raw_y -= dy;

        // If the user reverses fingers back to neutral, seat cleanly at 0.0 and consume
        // this zero-crossing frame so leftover reversal delta doesn't jolt WebKit past scrollTop==0.
        if ((m_rubber_edge_sign > 0 && m_rubber_raw_y <= 0.0) ||
            (m_rubber_edge_sign < 0 && m_rubber_raw_y >= 0.0)) {
            m_rubber_active = false;
            m_rubber_speculative = false;
            m_rubber_edge_sign = 0;
            m_rubber_raw_y = 0.0;
            apply_rubber_offset(0.0);
            return true;
        }

        apply_rubber_offset(compute_apple_rubberband(m_rubber_raw_y, viewport_height()));
        return true;
    }

    // Only engage rubberband on clearly vertical pulls (avoids accidental horizontal/diagonal triggers)
    if (dy == 0.0 || std::abs(dy) < 1.5 * std::abs(dx)) {
        return false;
    }

    if (!m_probe_ready || m_probe_overscroll_y_blocked) {
        return false;
    }

    // Pulling past top edge (dy < 0 => content translates downward, +Y)
    if (dy < 0.0) {
        if (!m_probe_can_scroll_up) {
            stop_rubber_spring();
            m_rubber_spring_allow_refresh = false;
            m_scrolled_down_from_top_px = 0.0;
            m_rubber_active = true;
            m_rubber_speculative = m_probe_in_flight;
            m_rubber_edge_sign = 1;
            m_rubber_raw_y = -dy;
            apply_rubber_offset(compute_apple_rubberband(m_rubber_raw_y, viewport_height()));
            return true;
        }
        // Re-probe periodically while scrolling upward so hitting the top edge mid-gesture
        // transitions into rubberbanding without lifting fingers
        if (!m_probe_in_flight && (now_us - m_last_probe_us) >= kEdgeReprobeIntervalUs) {
            double px = m_has_cursor_pos ? m_cursor_x : (m_widgets.page_tabview_box ? gtk_widget_get_width(m_widgets.page_tabview_box) * 0.5 : 0.0);
            double py = m_has_cursor_pos ? m_cursor_y : (m_widgets.page_tabview_box ? gtk_widget_get_height(m_widgets.page_tabview_box) * 0.5 : 0.0);
            start_scroll_edge_probe(px, py, false);
        }
        return false;
    }

    // Pulling past bottom edge (dy > 0 => content translates upward, -Y)
    if (dy > 0.0) {
        if (!m_probe_can_scroll_down) {
            stop_rubber_spring();
            m_rubber_spring_allow_refresh = false;
            hide_pull_refresh_pill();
            m_rubber_active = true;
            m_rubber_speculative = m_probe_in_flight;
            m_rubber_edge_sign = -1;
            m_rubber_raw_y = -dy;
            apply_rubber_offset(compute_apple_rubberband(m_rubber_raw_y, viewport_height()));
            return true;
        }
        // User is actually scrolling downward into the page: only disqualify pull-to-refresh
        // after deliberate downward reading scroll (small overshoot when returning to 0 stays eligible).
        if (m_pull_refresh_eligible) {
            m_scrolled_down_from_top_px += dy;
            if (m_scrolled_down_from_top_px > kPullRefreshDownScrollCancelPx) {
                m_pull_refresh_eligible = false;
            }
        }
        if (!m_probe_in_flight && (now_us - m_last_probe_us) >= kEdgeReprobeIntervalUs) {
            double px = m_has_cursor_pos ? m_cursor_x : (m_widgets.page_tabview_box ? gtk_widget_get_width(m_widgets.page_tabview_box) * 0.5 : 0.0);
            double py = m_has_cursor_pos ? m_cursor_y : (m_widgets.page_tabview_box ? gtk_widget_get_height(m_widgets.page_tabview_box) * 0.5 : 0.0);
            start_scroll_edge_probe(px, py, false);
        }
        return false;
    }

    return false;
}

void TrackpadGestures::on_scroll_decelerate(
    GtkEventControllerScroll* /*ctrl*/, gdouble vel_x, gdouble vel_y, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || self->m_pinch_active || !self->can_handle_page_gesture()) return;
    if (self->m_ctrl_scroll_last_us != 0 &&
        (g_get_monotonic_time() - self->m_ctrl_scroll_last_us) <= kCtrlScrollResetUs)
    {
        return;
    }
    if (!self->m_widgets.liquid_glass_view) return;
    if (self->m_rubber_active || self->m_rubber_tick_id != 0 || self->m_pill_tick_id != 0) return;
    if (!self->m_probe_ready || self->m_probe_overscroll_y_blocked) return;

    // If user flicks sharply into an edge while already at that edge, bounce off with a
    // crisp critically-damped impulse just like macOS Safari / iOS UIScrollView.
    if (std::abs(vel_y) <= std::abs(vel_x) * 1.2 || std::abs(vel_y) < 120.0) {
        return;
    }

    if (vel_y < -120.0 && !self->m_probe_can_scroll_up) {
        self->m_rubber_spring_allow_refresh = false;
        double impulse = std::clamp(-vel_y * 0.42, 0.0, 2400.0);
        self->start_rubber_spring(impulse);
    } else if (vel_y > 120.0 && !self->m_probe_can_scroll_down) {
        self->m_rubber_spring_allow_refresh = false;
        double impulse = std::clamp(-vel_y * 0.42, -2400.0, 0.0);
        self->start_rubber_spring(impulse);
    }
}

gboolean TrackpadGestures::on_scroll(
    GtkEventControllerScroll* ctrl, gdouble dx, gdouble dy, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || self->m_pinch_active) return FALSE;

    // Ctrl + mouse wheel or Ctrl + two-finger touchpad scroll zooms the page cleanly (50%-300%)
    if (GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
        ev && gdk_event_get_event_type(ev) == GDK_SCROLL)
    {
        const GdkModifierType mods = gdk_event_get_modifier_state(ev);
        const bool ctrl_only = (mods & GDK_CONTROL_MASK) &&
            !(mods & (GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK));
        if (ctrl_only && self->can_handle_page_gesture()) {
            if (gdk_scroll_event_is_stop(ev)) {
                self->m_ctrl_scroll_accum_y = 0.0;
                return TRUE;
            }
            if (gdk_scroll_event_get_unit(ev) == GDK_SCROLL_UNIT_WHEEL ||
                gdk_scroll_event_get_direction(ev) != GDK_SCROLL_SMOOTH)
            {
                if (dy < 0.0) {
                    main_window_zoom_in(self->m_widgets.window);
                } else if (dy > 0.0) {
                    main_window_zoom_out(self->m_widgets.window);
                }
                self->m_ctrl_scroll_accum_y = 0.0;
                return TRUE;
            }
            const gint64 now_us = g_get_monotonic_time();
            if (self->m_ctrl_scroll_last_us == 0 || (now_us - self->m_ctrl_scroll_last_us) > kCtrlScrollResetUs) {
                self->m_ctrl_scroll_accum_y = 0.0;
            }
            self->m_ctrl_scroll_last_us = now_us;
            if ((self->m_ctrl_scroll_accum_y > 0.0 && dy < 0.0) ||
                (self->m_ctrl_scroll_accum_y < 0.0 && dy > 0.0)) {
                self->m_ctrl_scroll_accum_y = 0.0;
            }
            self->m_ctrl_scroll_accum_y += dy;
            while (self->m_ctrl_scroll_accum_y <= -kCtrlScrollStepPx) {
                main_window_zoom_in(self->m_widgets.window);
                self->m_ctrl_scroll_accum_y += kCtrlScrollStepPx;
            }
            while (self->m_ctrl_scroll_accum_y >= kCtrlScrollStepPx) {
                main_window_zoom_out(self->m_widgets.window);
                self->m_ctrl_scroll_accum_y -= kCtrlScrollStepPx;
            }
            return TRUE;
        }
    }

    if (!self->is_touchpad_scroll_event(GTK_EVENT_CONTROLLER(ctrl))) {
        return FALSE;
    }

    GdkEvent* ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
    if (ev && gdk_scroll_event_is_stop(ev)) {
        bool was_consumed = (self->m_swipe_state == SwipeState::SwipingBack ||
                             self->m_swipe_state == SwipeState::SwipingForward ||
                             self->m_rubber_active);
        self->finish_scroll_gesture();
        return was_consumed ? TRUE : FALSE;
    }

    if (self->m_swipe_state == SwipeState::Idle) {
        self->begin_scroll_gesture(self->m_cursor_x, self->m_cursor_y, self->m_has_cursor_pos);
    }

    // Active horizontal history swipe takes exclusive control until release
    if (self->m_swipe_state == SwipeState::SwipingBack || self->m_swipe_state == SwipeState::SwipingForward) {
        self->arm_inactivity_timer();
        const bool is_back = (self->m_swipe_state == SwipeState::SwipingBack);
        const double delta_towards_commit = is_back ? -dx : dx;
        const gint64 now_us = g_get_monotonic_time();
        if (self->m_last_swipe_event_us > 0) {
            double dt = static_cast<double>(now_us - self->m_last_swipe_event_us) / 1e6;
            if (dt > 0.001 && dt < 0.1) {
                double inst_v = delta_towards_commit / dt;
                self->m_last_swipe_vel_x = self->m_last_swipe_vel_x * 0.55 + inst_v * 0.45;
            }
        }
        self->m_last_swipe_event_us = now_us;

        const double next_raw = self->m_swipe_raw_distance + delta_towards_commit;
        if (next_raw > 0.0) {
            self->m_swipe_raw_distance = next_raw;
            self->m_swipe_reverse_accum = 0.0;
            self->update_swipe_visuals();
            return TRUE;
        }

        // User reversed back to (or past) 0 without lifting fingers.
        self->m_swipe_raw_distance = 0.0;
        self->m_swipe_reverse_accum += -next_raw;

        // If user keeps swiping past 0 into the opposite history direction, smoothly switch pills.
        if (self->m_swipe_reverse_accum >= kSwipeReverseSwitchPx && self->can_handle_page_gesture()) {
            OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(self->m_widgets.window);
            const bool can_switch = tab_view && !self->m_probe_overscroll_blocked &&
                (is_back
                    ? (!self->m_probe_can_scroll_right && orion_webview_tab_view_can_go_forward(tab_view))
                    : (!self->m_probe_can_scroll_left && orion_webview_tab_view_can_go_back(tab_view)));
            if (can_switch) {
                const double carry = self->m_swipe_reverse_accum - kSwipeReverseSwitchPx;
                self->m_swipe_state = is_back ? SwipeState::SwipingForward : SwipeState::SwipingBack;
                self->m_pill_is_back = !is_back;
                self->m_swipe_raw_distance = carry;
                self->m_swipe_reverse_accum = 0.0;
                self->m_last_swipe_vel_x = -self->m_last_swipe_vel_x;
                self->update_swipe_visuals();
                return TRUE;
            }
        }

        self->update_swipe_visuals();
        return TRUE;
    }

    // While probing gesture direction, classify horizontal vs vertical FIRST so micro-dy jitter
    // at scrollTop==0 never lets vertical rubberband hijack a 2-finger horizontal back/forward swipe.
    if (self->m_swipe_state == SwipeState::Probing) {
        self->arm_inactivity_timer();
        self->m_accum_dx += dx;
        self->m_accum_dy += dy;

        double abs_dx = std::abs(self->m_accum_dx);
        double abs_dy = std::abs(self->m_accum_dy);

        if (abs_dy >= kVerticalLockDeadzonePx && abs_dx < kSwipeHorizontalRatio * abs_dy) {
            self->m_swipe_state = SwipeState::LockedScroll;
            if (self->handle_vertical_rubberband(dx, dy)) {
                return TRUE;
            }
            return FALSE;
        }

        if (abs_dx >= kSwipeDeadzonePx && abs_dx >= kSwipeHorizontalRatio * abs_dy) {
            if (self->try_enter_horizontal_swipe()) {
                return TRUE;
            }
            // While waiting a few ms for the WebProcess JS edge probe on a clear horizontal
            // swipe, prevent premature micro-scroll drift without cancelling the gesture.
            return (self->m_swipe_state == SwipeState::Probing) ? TRUE : FALSE;
        }

        return FALSE;
    }

    // Vertical iOS/macOS rubberband overscroll bounce (only once locked to vertical scroll)
    if (self->handle_vertical_rubberband(dx, dy)) {
        self->m_swipe_state = SwipeState::LockedScroll;
        self->arm_inactivity_timer();
        return TRUE;
    }

    if (self->m_swipe_state == SwipeState::LockedScroll) {
        self->arm_inactivity_timer();
        return FALSE;
    }

    return FALSE;
}

void TrackpadGestures::on_scroll_end(GtkEventControllerScroll* /*ctrl*/, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed) return;
    self->finish_scroll_gesture();
}

void TrackpadGestures::finish_scroll_gesture(bool cancelled)
{
    clear_inactivity_timer();

    SwipeState state = m_swipe_state;
    double raw = m_swipe_raw_distance;
    double accum_dx = m_accum_dx;
    double accum_dy = m_accum_dy;
    double release_vel_x = m_last_swipe_vel_x;
    bool was_rubber = m_rubber_active;
    int rubber_edge_sign = m_rubber_edge_sign;
    bool was_eligible = m_pull_refresh_eligible;
    bool trigger_refresh = !cancelled && was_rubber && (rubber_edge_sign == 1) && m_pull_refresh_armed;

    m_swipe_state = SwipeState::Idle;
    m_pending_nav_dir = 0;
    m_accum_dx = 0.0;
    m_accum_dy = 0.0;
    m_swipe_raw_distance = 0.0;
    m_swipe_reverse_accum = 0.0;
    m_last_swipe_vel_x = 0.0;
    m_last_swipe_event_us = 0;
    m_pull_refresh_armed = false;
    m_pull_refresh_eligible = false;
    m_pull_refresh_probe_pending = false;
    m_scrolled_down_from_top_px = 0.0;

    if (was_rubber || (std::abs(m_rubber_y) > kRubberSettleEpsPx && m_rubber_tick_id == 0)) {
        m_rubber_active = false;
        m_rubber_speculative = false;
        m_rubber_edge_sign = 0;
        m_rubber_raw_y = 0.0;
        double release_v = cancelled ? 0.0 : std::clamp(m_last_scroll_vel_y * 0.25, -1400.0, 1400.0);
        m_last_scroll_vel_y = 0.0;
        m_last_scroll_event_us = 0;
        m_rubber_spring_allow_refresh = (was_rubber && rubber_edge_sign == 1 && was_eligible && !trigger_refresh);
        if (trigger_refresh && can_handle_page_gesture()) {
            m_refresh_spin_out = true;
            m_refresh_spin_vel_deg = kPullRefreshReleaseSpinVelDegPerSec;
            if (OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window)) {
                orion_webview_tab_content_reload(content);
            }
        }
        start_rubber_spring(release_v);
    }

    // Handle ultra-fast horizontal flicks that released before the async JS probe returned
    if (!cancelled && state == SwipeState::Probing && can_handle_page_gesture()) {
        double abs_dx = std::abs(accum_dx);
        double abs_dy = std::abs(accum_dy);
        if (abs_dx >= (kSwipeDeadzonePx + kSwipeCommitThresholdPx) &&
            abs_dx >= kSwipeHorizontalRatio * abs_dy &&
            (!m_horiz_probe_ready || !m_probe_overscroll_blocked)) {
            OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(m_widgets.window);
            if (tab_view) {
                if (accum_dx < 0.0 && (!m_horiz_probe_ready || !m_probe_can_scroll_left) &&
                    orion_webview_tab_view_can_go_back(tab_view)) {
                    orion_webview_tab_view_go_back(tab_view);
                } else if (accum_dx > 0.0 && (!m_horiz_probe_ready || !m_probe_can_scroll_right) &&
                           orion_webview_tab_view_can_go_forward(tab_view)) {
                    orion_webview_tab_view_go_forward(tab_view);
                }
            }
        }
        return;
    }

    if (state != SwipeState::SwipingBack && state != SwipeState::SwipingForward) {
        return;
    }

    bool is_back = (state == SwipeState::SwipingBack);
    bool committed = false;
    bool should_commit = !cancelled &&
        ((raw >= kSwipeCommitThresholdPx) ||
         (raw >= kSwipeFlickMinDistPx && release_vel_x >= kSwipeFlickMinVelPxPerSec));

    if (should_commit && can_handle_page_gesture()) {
        OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(m_widgets.window);
        if (tab_view) {
            if (is_back && orion_webview_tab_view_can_go_back(tab_view)) {
                m_pending_nav_dir = -1;
                committed = true;
            } else if (!is_back && orion_webview_tab_view_can_go_forward(tab_view)) {
                m_pending_nav_dir = 1;
                committed = true;
            }
        }
    }

    start_pill_animation(committed ? PillAnimMode::FadeOut : PillAnimMode::SpringBack, is_back);
}

void TrackpadGestures::execute_pending_navigation()
{
    const int nav_dir = m_pending_nav_dir;
    m_pending_nav_dir = 0;
    if (nav_dir == 0 || m_disposed || !can_handle_page_gesture()) return;
    if (OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(m_widgets.window)) {
        if (nav_dir < 0 && orion_webview_tab_view_can_go_back(tab_view)) {
            orion_webview_tab_view_go_back(tab_view);
        } else if (nav_dir > 0 && orion_webview_tab_view_can_go_forward(tab_view)) {
            orion_webview_tab_view_go_forward(tab_view);
        }
    }
}

void TrackpadGestures::update_swipe_visuals()
{
    GtkWidget* active_pill = m_pill_is_back ? m_widgets.swipe_back_pill : m_widgets.swipe_forward_pill;
    GtkWidget* other_pill = m_pill_is_back ? m_widgets.swipe_forward_pill : m_widgets.swipe_back_pill;

    if (other_pill && gtk_widget_get_visible(other_pill)) {
        set_pill_scale(other_pill, 1.0);
        set_pill_tx(other_pill, 0.0);
        gtk_widget_set_opacity(other_pill, 0.0);
        gtk_widget_remove_css_class(other_pill, "armed");
        gtk_widget_set_visible(other_pill, FALSE);
    }
    if (!active_pill) return;

    if (m_swipe_raw_distance <= 0.01) {
        m_pill_travel = 0.0;
        m_swipe_page_offset_x = 0.0;
        m_pill_opacity = 0.0;
        m_pill_scale = kGesturePillMinScale;
        gtk_widget_remove_css_class(active_pill, "armed");
        set_pill_scale(active_pill, kGesturePillMinScale);
        set_pill_tx(active_pill, 0.0);
        gtk_widget_set_opacity(active_pill, 0.0);
        if (gtk_widget_get_visible(active_pill)) {
            gtk_widget_set_visible(active_pill, FALSE);
        }
        apply_overscroll_offsets();
        if (m_widgets.liquid_glass_view) {
            gtk_widget_queue_draw(GTK_WIDGET(m_widgets.liquid_glass_view));
        }
        return;
    }

    m_pill_travel = compute_swipe_travel(m_swipe_raw_distance);
    m_swipe_page_offset_x = m_pill_is_back ? m_pill_travel : -m_pill_travel;
    const double progress = std::clamp(m_swipe_raw_distance / kSwipeCommitThresholdPx, 0.0, 1.0);
    m_pill_opacity = std::clamp(m_swipe_raw_distance / kSwipeFadeInPx, 0.0, 1.0);
    const bool armed = (m_swipe_raw_distance >= kSwipeCommitThresholdPx);
    m_pill_scale = kGesturePillMinScale +
                   (1.0 - kGesturePillMinScale) * ease_out_cubic(progress) +
                   (armed ? kGesturePillArmedBumpScale : 0.0);

    if (armed) {
        gtk_widget_add_css_class(active_pill, "armed");
    } else {
        gtk_widget_remove_css_class(active_pill, "armed");
    }

    set_pill_scale(active_pill, m_pill_scale);
    set_pill_tx(active_pill, compute_swipe_pill_tx(m_pill_is_back, std::abs(m_swipe_page_offset_x)));
    gtk_widget_set_opacity(active_pill, m_pill_opacity);
    if (!gtk_widget_get_visible(active_pill)) {
        gtk_widget_set_visible(active_pill, TRUE);
    }

    apply_overscroll_offsets();
    if (m_widgets.liquid_glass_view) {
        gtk_widget_queue_draw(GTK_WIDGET(m_widgets.liquid_glass_view));
    }
}

void TrackpadGestures::start_pill_animation(PillAnimMode mode, bool is_back)
{
    stop_pill_animation();

    GtkWidget* pill = is_back ? m_widgets.swipe_back_pill : m_widgets.swipe_forward_pill;
    if (!pill || !gtk_widget_get_visible(pill) || !m_widgets.page_content_overlay) {
        hide_swipe_pills();
        execute_pending_navigation();
        return;
    }

    m_pill_is_back = is_back;
    m_pill_anim_mode = mode;
    m_pill_anim_start_us = 0;
    m_pill_anim_start_travel = m_pill_travel;
    m_pill_anim_start_opacity = m_pill_opacity;
    m_pill_anim_start_scale = m_pill_scale;
    m_pill_anim_start_page_x = m_swipe_page_offset_x;

    m_pill_tick_id = gtk_widget_add_tick_callback(
        GTK_WIDGET(m_widgets.page_content_overlay),
        on_pill_anim_tick,
        this,
        nullptr
    );
}

void TrackpadGestures::stop_pill_animation()
{
    if (m_pill_tick_id && m_widgets.page_content_overlay) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(m_widgets.page_content_overlay), m_pill_tick_id);
    }
    m_pill_tick_id = 0;
    m_pill_anim_mode = PillAnimMode::None;
}

void TrackpadGestures::hide_swipe_pills()
{
    m_pill_travel = 0.0;
    m_pill_opacity = 0.0;
    m_pill_scale = 1.0;
    if (std::abs(m_swipe_page_offset_x) > 0.01) {
        m_swipe_page_offset_x = 0.0;
        apply_overscroll_offsets();
    }
    if (m_widgets.swipe_back_pill) {
        set_pill_scale(m_widgets.swipe_back_pill, 1.0);
        set_pill_tx(m_widgets.swipe_back_pill, 0.0);
        gtk_widget_remove_css_class(m_widgets.swipe_back_pill, "armed");
        gtk_widget_set_opacity(m_widgets.swipe_back_pill, 0.0);
        gtk_widget_set_visible(m_widgets.swipe_back_pill, FALSE);
    }
    if (m_widgets.swipe_forward_pill) {
        set_pill_scale(m_widgets.swipe_forward_pill, 1.0);
        set_pill_tx(m_widgets.swipe_forward_pill, 0.0);
        gtk_widget_remove_css_class(m_widgets.swipe_forward_pill, "armed");
        gtk_widget_set_opacity(m_widgets.swipe_forward_pill, 0.0);
        gtk_widget_set_visible(m_widgets.swipe_forward_pill, FALSE);
    }
}

gboolean TrackpadGestures::on_pill_anim_tick(
    GtkWidget* widget, GdkFrameClock* frame_clock, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || self->m_pill_anim_mode == PillAnimMode::None) {
        self->m_pill_tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    gint64 now = gdk_frame_clock_get_frame_time(frame_clock);
    if (self->m_pill_anim_start_us == 0) {
        self->m_pill_anim_start_us = now;
    }

    gint64 duration = (self->m_pill_anim_mode == PillAnimMode::FadeOut)
        ? kSwipeFadeOutDurationUs
        : kSwipeSpringBackDurationUs;
    double progress = duration > 0
        ? std::clamp(static_cast<double>(now - self->m_pill_anim_start_us) / static_cast<double>(duration), 0.0, 1.0)
        : 1.0;
    double eased = ease_out_cubic(progress);

    GtkWidget* pill = self->m_pill_is_back ? self->m_widgets.swipe_back_pill : self->m_widgets.swipe_forward_pill;
    if (!pill) {
        self->m_pill_tick_id = 0;
        self->m_pill_anim_mode = PillAnimMode::None;
        return G_SOURCE_REMOVE;
    }

    if (self->m_pill_anim_mode == PillAnimMode::FadeOut) {
        self->m_pill_travel = self->m_pill_anim_start_travel * (1.0 - eased);
        self->m_swipe_page_offset_x = self->m_pill_anim_start_page_x * (1.0 - eased);
        self->m_pill_scale = self->m_pill_anim_start_scale + 0.06 * eased;
        self->m_pill_opacity = self->m_pill_anim_start_opacity * (1.0 - eased);
    } else {
        self->m_pill_travel = self->m_pill_anim_start_travel * (1.0 - eased);
        self->m_swipe_page_offset_x = self->m_pill_anim_start_page_x * (1.0 - eased);
        self->m_pill_scale = self->m_pill_anim_start_scale + (kGesturePillMinScale - self->m_pill_anim_start_scale) * eased;
        self->m_pill_opacity = self->m_pill_anim_start_opacity * (1.0 - eased);
    }

    set_pill_scale(pill, self->m_pill_scale);
    set_pill_tx(pill, compute_swipe_pill_tx(self->m_pill_is_back, std::abs(self->m_swipe_page_offset_x)));
    gtk_widget_set_opacity(pill, self->m_pill_opacity);
    self->apply_overscroll_offsets();
    if (self->m_widgets.liquid_glass_view) {
        gtk_widget_queue_draw(GTK_WIDGET(self->m_widgets.liquid_glass_view));
    }

    if (progress >= 1.0) {
        self->m_pill_tick_id = 0;
        self->m_pill_anim_mode = PillAnimMode::None;
        self->hide_swipe_pills();

        // Execute navigation AFTER the GPU slide-back animation completes so WebKit never
        // stalls or jitters mid-animation.
        self->execute_pending_navigation();
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void TrackpadGestures::arm_inactivity_timer()
{
    clear_inactivity_timer();
    m_swipe_inactivity_timer_id = g_timeout_add(
        kSwipeInactivityTimeoutMs, on_swipe_inactivity_timeout, this);
}

void TrackpadGestures::clear_inactivity_timer()
{
    if (m_swipe_inactivity_timer_id) {
        g_source_remove(m_swipe_inactivity_timer_id);
        m_swipe_inactivity_timer_id = 0;
    }
}

gboolean TrackpadGestures::on_swipe_inactivity_timeout(gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    self->m_swipe_inactivity_timer_id = 0;
    if (!self->m_disposed && self->m_swipe_state != SwipeState::Idle) {
        // Safety net for missed scroll-end: always cancel cleanly without committing reload/nav.
        self->finish_scroll_gesture(/*cancelled=*/true);
    }
    return G_SOURCE_REMOVE;
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void TrackpadGestures::on_webview_magnification_notify(
    GObject* obj, GParamSpec* /*pspec*/, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || !self->m_widgets.window) return;

    WebKitWebView* wv = WEBKIT_WEB_VIEW(obj);
    if (!self->m_applying_fallback_mag) {
        self->m_pinch_native_mag_seen = true;
    }

    int64_t effective_pct = compute_effective_zoom_percent(wv);
    main_window_update_page_zoom_button(self->m_widgets.window, effective_pct);
    self->show_zoom_hud(effective_pct);
}
#endif

gboolean TrackpadGestures::on_pinch_event(
    GtkEventControllerLegacy* ctrl, GdkEvent* event, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || !event) return FALSE;
    if (gdk_event_get_event_type(event) != GDK_TOUCHPAD_PINCH) return FALSE;
    if (gdk_touchpad_event_get_n_fingers(event) != 2) return FALSE;

    GtkWidget* attached = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl));
    bool is_overview_controller = (attached == GTK_WIDGET(self->m_widgets.tab_overview));
    bool overview_open = self->m_widgets.tab_overview && adw_tab_overview_get_open(self->m_widgets.tab_overview);

    // Route strictly: overview controller only acts when Tab Overview is open;
    // page controller only acts when Tab Overview is closed.
    if (is_overview_controller && !overview_open) return FALSE;
    if (!is_overview_controller && overview_open) return FALSE;

    const GdkModifierType mods = gdk_event_get_modifier_state(event);
    const bool ctrl_held = (mods & GDK_CONTROL_MASK) != 0;

    GdkTouchpadGesturePhase phase = gdk_touchpad_event_get_gesture_phase(event);
    switch (phase) {
        case GDK_TOUCHPAD_GESTURE_PHASE_BEGIN:
            return self->handle_pinch_begin(ctrl_held);
        case GDK_TOUCHPAD_GESTURE_PHASE_UPDATE:
            return self->handle_pinch_update(gdk_touchpad_event_get_pinch_scale(event), ctrl_held);
        case GDK_TOUCHPAD_GESTURE_PHASE_END:
            return self->handle_pinch_end(/*cancelled=*/false);
        case GDK_TOUCHPAD_GESTURE_PHASE_CANCEL:
            return self->handle_pinch_end(/*cancelled=*/true);
        default:
            return FALSE;
    }
}

AdwTabPage* TrackpadGestures::pick_overview_page_at_cursor() const
{
    if (!m_widgets.tab_overview || !m_has_overview_cursor_pos) return nullptr;
    GtkWidget* picked = gtk_widget_pick(
        GTK_WIDGET(m_widgets.tab_overview),
        m_overview_cursor_x,
        m_overview_cursor_y,
        GTK_PICK_DEFAULT);
    for (GtkWidget* w = picked; w != nullptr; w = gtk_widget_get_parent(w)) {
        if (g_strcmp0(gtk_widget_get_css_name(w), "tabthumbnail") == 0) {
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(w), "page")) {
                AdwTabPage* page = nullptr;
                g_object_get(w, "page", &page, nullptr);
                if (page) {
                    return page; // caller must unref
                }
            }
            break;
        }
    }
    return nullptr;
}

void TrackpadGestures::select_overview_pinch_target_and_close()
{
    if (!m_widgets.tab_overview || !m_widgets.window) return;
    AdwTabPage* target_page = ADW_TAB_PAGE(g_weak_ref_get(&m_pinch_target_page_ref));
    if (!target_page) {
        target_page = pick_overview_page_at_cursor();
    }
    if (target_page) {
        if (AdwTabView* tv = adw_tab_overview_get_view(m_widgets.tab_overview)) {
            if (adw_tab_view_get_selected_page(tv) != target_page) {
                adw_tab_view_set_selected_page(tv, target_page);
            }
        }
        g_object_unref(target_page);
    }
    g_weak_ref_set(&m_pinch_target_page_ref, nullptr);
    main_window_hide_tab_overview(m_widgets.window);
}

void TrackpadGestures::stop_pinch_reset_animation()
{
    if (m_pinch_anim_tick_id && m_widgets.liquid_glass_view) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(m_widgets.liquid_glass_view), m_pinch_anim_tick_id);
    }
    m_pinch_anim_tick_id = 0;
}

void TrackpadGestures::start_pinch_reset_animation()
{
    stop_pinch_reset_animation();
    if (m_disposed || !m_widgets.liquid_glass_view) return;
    if (m_pinch_visual_scale >= 0.999) {
        m_pinch_visual_scale = 1.0;
        orion_liquid_glass_view_set_pinch_scale(m_widgets.liquid_glass_view, 1.0);
        return;
    }
    m_pinch_anim_start_us = 0;
    m_pinch_anim_start_scale = m_pinch_visual_scale;
    m_pinch_anim_tick_id = gtk_widget_add_tick_callback(
        GTK_WIDGET(m_widgets.liquid_glass_view),
        on_pinch_reset_tick,
        this,
        nullptr);
}

gboolean TrackpadGestures::on_pinch_reset_tick(
    GtkWidget* /*widget*/, GdkFrameClock* frame_clock, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || !self->m_widgets.liquid_glass_view) {
        self->m_pinch_anim_tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    const gint64 now = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->m_pinch_anim_start_us == 0) {
        self->m_pinch_anim_start_us = now;
    }
    const double t = std::clamp(
        static_cast<double>(now - self->m_pinch_anim_start_us) / static_cast<double>(kPinchResetDurationUs),
        0.0, 1.0);
    const double eased = ease_out_cubic(t);
    self->m_pinch_visual_scale = self->m_pinch_anim_start_scale + (1.0 - self->m_pinch_anim_start_scale) * eased;
    orion_liquid_glass_view_set_pinch_scale(self->m_widgets.liquid_glass_view, self->m_pinch_visual_scale);
    if (t >= 1.0) {
        self->m_pinch_visual_scale = 1.0;
        self->m_pinch_anim_tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void TrackpadGestures::cancel_active_pinch()
{
    stop_pinch_reset_animation();
    if (m_widgets.liquid_glass_view && m_pinch_visual_scale < 0.999) {
        orion_liquid_glass_view_set_pinch_scale(m_widgets.liquid_glass_view, 1.0);
    }
    g_weak_ref_set(&m_pinch_target_page_ref, nullptr);
    m_pinch_active = false;
    m_pinch_started_in_overview = false;
    m_pinch_native_mag_seen = false;
    m_pinch_fallback_active = false;
    m_pinch_ctrl_zoom = false;
    m_pinch_layout_zoom_active = false;
    m_pinch_overview_tracking = false;
    m_pinch_overview_triggered = false;
    m_pinch_event_count = 0;
    m_pinch_max_scale = 1.0;
    m_pinch_visual_scale = 1.0;
}

gboolean TrackpadGestures::handle_pinch_begin(bool ctrl_held)
{
    bool overview_open = m_widgets.tab_overview && adw_tab_overview_get_open(m_widgets.tab_overview);

    stop_pinch_reset_animation();
    if (m_widgets.liquid_glass_view && m_pinch_visual_scale < 0.999) {
        orion_liquid_glass_view_set_pinch_scale(m_widgets.liquid_glass_view, 1.0);
    }
    m_pinch_active = true;
    m_pinch_started_in_overview = overview_open;
    m_pinch_native_mag_seen = false;
    m_pinch_fallback_active = false;
    m_pinch_ctrl_zoom = ctrl_held && !overview_open;
    m_pinch_layout_zoom_active = false;
    m_pinch_overview_tracking = false;
    m_pinch_overview_triggered = false;
    m_pinch_event_count = 0;
    m_pinch_max_scale = 1.0;
    m_pinch_start_mag = 1.0;
    m_pinch_start_zoom_level = 1.0;
    m_pinch_visual_scale = 1.0;
    g_weak_ref_set(&m_pinch_target_page_ref, nullptr);

    if (overview_open) {
        if (AdwTabPage* hovered = pick_overview_page_at_cursor()) {
            g_weak_ref_set(&m_pinch_target_page_ref, hovered);
            g_object_unref(hovered);
        }
        return FALSE;
    }

    if (!can_handle_page_gesture()) {
        m_pinch_active = false;
        return FALSE;
    }

    cancel_active_swipe();

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window);
    if (content && !orion_webview_tab_content_is_on_custom_widget(content)) {
        WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(content);
        if (wv) {
            m_pinch_start_mag = get_webview_magnification(wv);
            m_pinch_start_zoom_level = webkit_web_view_get_zoom_level(wv);
        }
    }
#endif
    return m_pinch_ctrl_zoom ? TRUE : FALSE;
}

gboolean TrackpadGestures::handle_pinch_update(double scale, bool ctrl_held)
{
    if (!m_pinch_active || scale <= 0.0) return FALSE;

    if (m_pinch_started_in_overview) {
        m_pinch_max_scale = std::max(m_pinch_max_scale, scale);
        if (!m_pinch_overview_triggered &&
            m_widgets.tab_overview &&
            adw_tab_overview_get_open(m_widgets.tab_overview))
        {
            if (AdwTabPage* existing = ADW_TAB_PAGE(g_weak_ref_get(&m_pinch_target_page_ref))) {
                g_object_unref(existing);
            } else if (AdwTabPage* hovered = pick_overview_page_at_cursor()) {
                g_weak_ref_set(&m_pinch_target_page_ref, hovered);
                g_object_unref(hovered);
            }

            if (scale >= kPinchOverviewCloseScale) {
                m_pinch_overview_triggered = true;
                select_overview_pinch_target_and_close();
                return TRUE;
            }
        }
        return m_pinch_overview_triggered ? TRUE : FALSE;
    }

    if (m_pinch_overview_triggered) return TRUE;
    if (!can_handle_page_gesture()) return FALSE;

    ++m_pinch_event_count;
    m_pinch_max_scale = std::max(m_pinch_max_scale, scale);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window);
    WebKitWebView* wv = (content && !orion_webview_tab_content_is_on_custom_widget(content))
        ? orion_webview_tab_content_get_displayed_webview(content)
        : nullptr;

    // Ctrl + two-finger pinch: continuous full-range layout zoom in & out (50% - 300%),
    // never hijacked by Tab Overview even when zooming out below 100%.
    if (wv && (m_pinch_ctrl_zoom || (ctrl_held && !m_pinch_overview_tracking))) {
        m_pinch_ctrl_zoom = true;
        const double base_effective = m_pinch_start_zoom_level * m_pinch_start_mag;
        const double target_zoom = std::clamp(base_effective * scale, kLayoutZoomMin, kLayoutZoomMax);
        if (get_webview_magnification(wv) > kMagnificationMin + 0.001) {
            m_applying_fallback_mag = true;
            set_webview_magnification(wv, kMagnificationMin);
            m_applying_fallback_mag = false;
        }
        webkit_web_view_set_zoom_level(wv, target_zoom);
        const int64_t effective_pct = compute_effective_zoom_percent(wv);
        main_window_update_page_zoom_button(m_widgets.window, effective_pct);
        show_zoom_hud(effective_pct);
        return TRUE;
    }

    if (wv && !m_pinch_fallback_active && !m_pinch_layout_zoom_active && !m_pinch_overview_tracking) {
        double cur_mag = get_webview_magnification(wv);
        if (std::abs(cur_mag - m_pinch_start_mag) > 0.015) {
            m_pinch_native_mag_seen = true;
        }
    }

    // If the page is currently zoomed via layout zoom (e.g. Ctrl+=/Ctrl+- or Ctrl+pinch),
    // plain two-finger pinch smoothly adjusts layout zoom back in/out instead of hijacking
    // into Tab Overview while zoomed in.
    if (wv && !m_pinch_fallback_active && !m_pinch_overview_tracking && !m_pinch_native_mag_seen &&
        m_pinch_start_mag <= kMagnificationActiveThreshold)
    {
        const bool zooming_out_from_layout = (m_pinch_start_zoom_level > kMagnificationActiveThreshold && scale <= kPinchFallbackInScale);
        const bool zooming_in_from_underzoom = (m_pinch_start_zoom_level < 0.99 && scale >= kPinchFallbackOutScale);
        if (m_pinch_layout_zoom_active || zooming_out_from_layout || zooming_in_from_underzoom) {
            m_pinch_layout_zoom_active = true;
            const double min_z = (m_pinch_start_zoom_level < 0.99) ? kLayoutZoomMin : 1.0;
            const double target_zoom = std::clamp(m_pinch_start_zoom_level * scale, min_z, kLayoutZoomMax);
            webkit_web_view_set_zoom_level(wv, target_zoom);
            const int64_t effective_pct = compute_effective_zoom_percent(wv);
            main_window_update_page_zoom_button(m_widgets.window, effective_pct);
            show_zoom_hud(effective_pct);
            return TRUE;
        }
    }
#else
    void* wv = nullptr;
#endif

    // If the user pinched in partway toward Tab Overview and then reversed to pinch OUT,
    // cleanly exit overview tracking and restore full 1.0 scale before zoom handling runs.
    if (m_pinch_overview_tracking && (scale >= 1.0 || m_pinch_max_scale >= kPinchOverviewMaxOutScale)) {
        m_pinch_overview_tracking = false;
        m_pinch_visual_scale = 1.0;
        if (m_widgets.liquid_glass_view) {
            orion_liquid_glass_view_set_pinch_scale(m_widgets.liquid_glass_view, 1.0);
        }
    }

    // Lightweight GPU finger-tracked pinch-in at 1.0x gives crisp tactile resistance
    // (1.0 -> 0.97) and hands off seamlessly into AdwTabOverview's spring without a snap-back jump.
    if (!m_pinch_fallback_active &&
        !m_pinch_layout_zoom_active &&
        !m_pinch_ctrl_zoom &&
        m_pinch_start_mag <= kMagnificationActiveThreshold &&
        m_pinch_start_zoom_level <= kMagnificationActiveThreshold &&
        m_pinch_max_scale < kPinchOverviewMaxOutScale &&
        (m_pinch_overview_tracking || scale <= kPinchOverviewTrackStartScale))
    {
        m_pinch_overview_tracking = true;
        m_pinch_visual_scale = std::clamp(1.0 - (1.0 - scale) * 0.30, 0.97, 1.0);
        if (m_widgets.liquid_glass_view) {
            orion_liquid_glass_view_set_pinch_scale(m_widgets.liquid_glass_view, m_pinch_visual_scale);
        }
        if (scale <= kPinchOverviewOpenScale) {
            m_pinch_overview_triggered = true;
            m_pinch_overview_tracking = false;
            main_window_show_tab_overview(m_widgets.window);
            start_pinch_reset_animation();
        }
        return TRUE;
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    // Safe fallback if WebKitGTK's native GtkGestureZoom did not handle this touchpad pinch:
    // stays completely passive whenever native magnification is already responding.
    if (wv && !m_pinch_native_mag_seen) {
        if (!m_pinch_fallback_active && m_pinch_event_count >= 2) {
            bool zooming_out_from_mag = (m_pinch_start_mag > kMagnificationActiveThreshold && scale <= kPinchFallbackInScale);
            bool zooming_in = (scale >= kPinchFallbackOutScale);
            if (zooming_in || zooming_out_from_mag) {
                m_pinch_fallback_active = true;
            }
        }

        if (m_pinch_fallback_active) {
            double target_mag = std::clamp(m_pinch_start_mag * scale, kMagnificationMin, kMagnificationMax);
            m_applying_fallback_mag = true;
            set_webview_magnification(wv, target_mag);
            m_applying_fallback_mag = false;

            int64_t effective_pct = compute_effective_zoom_percent(wv);
            main_window_update_page_zoom_button(m_widgets.window, effective_pct);
            show_zoom_hud(effective_pct);
            return TRUE;
        }
    }
#endif

    return FALSE;
}

gboolean TrackpadGestures::handle_pinch_end(bool cancelled)
{
    bool consume = m_pinch_overview_triggered || m_pinch_overview_tracking ||
                   m_pinch_fallback_active || m_pinch_ctrl_zoom || m_pinch_layout_zoom_active;

    if (!cancelled && m_pinch_active && m_pinch_started_in_overview && !m_pinch_overview_triggered &&
        m_pinch_max_scale >= kPinchOverviewReleaseCloseScale &&
        m_widgets.tab_overview && adw_tab_overview_get_open(m_widgets.tab_overview))
    {
        select_overview_pinch_target_and_close();
        consume = true;
    } else if (m_pinch_overview_tracking && !m_pinch_overview_triggered) {
        if (!cancelled && m_pinch_visual_scale <= kPinchOverviewReleaseOpenScale) {
            main_window_show_tab_overview(m_widgets.window);
        }
        start_pinch_reset_animation();
    } else if (m_pinch_visual_scale < 0.999) {
        start_pinch_reset_animation();
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (!cancelled && m_pinch_active && !m_pinch_started_in_overview && !m_pinch_overview_triggered &&
        !m_pinch_overview_tracking && m_widgets.window)
    {
        OrionWebviewTabContent* content = main_window_get_current_tab_content(m_widgets.window);
        if (content && !orion_webview_tab_content_is_on_custom_widget(content)) {
            WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(content);
            if (wv) {
                if (m_pinch_ctrl_zoom || m_pinch_layout_zoom_active) {
                    const double cur_zoom = webkit_web_view_get_zoom_level(wv);
                    if (std::abs(cur_zoom - 1.0) <= kLayoutZoomSnapEpsilon) {
                        webkit_web_view_set_zoom_level(wv, 1.0);
                        int64_t effective_pct = compute_effective_zoom_percent(wv);
                        main_window_update_page_zoom_button(m_widgets.window, effective_pct);
                        show_zoom_hud(effective_pct);
                    }
                } else {
                    double cur_mag = get_webview_magnification(wv);
                    // Cleanly snap near-1.0 magnification back to exact 1.0 so horizontal swipe immediately re-enables
                    if (cur_mag > kMagnificationMin && cur_mag < kMagnificationSnapThreshold) {
                        m_applying_fallback_mag = true;
                        set_webview_magnification(wv, kMagnificationMin);
                        m_applying_fallback_mag = false;

                        int64_t effective_pct = compute_effective_zoom_percent(wv);
                        main_window_update_page_zoom_button(m_widgets.window, effective_pct);
                        show_zoom_hud(effective_pct);
                    }
                }
            }
        }
    }
#endif

    g_weak_ref_set(&m_pinch_target_page_ref, nullptr);
    m_pinch_active = false;
    m_pinch_started_in_overview = false;
    m_pinch_native_mag_seen = false;
    m_pinch_fallback_active = false;
    m_pinch_ctrl_zoom = false;
    m_pinch_layout_zoom_active = false;
    m_pinch_overview_tracking = false;
    m_pinch_overview_triggered = false;
    m_pinch_event_count = 0;
    m_pinch_max_scale = 1.0;
    return consume ? TRUE : FALSE;
}

// ============================================================================
// Three-Finger Vertical Swipe Between Tabs With Live Morphing Pill Indicator
// ============================================================================

gboolean TrackpadGestures::on_three_finger_swipe_event(
    GtkEventControllerLegacy* /*ctrl*/, GdkEvent* event, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || !event) return FALSE;
    if (gdk_event_get_event_type(event) != GDK_TOUCHPAD_SWIPE) return FALSE;
    if (gdk_touchpad_event_get_n_fingers(event) != 3) return FALSE;

    const GdkTouchpadGesturePhase phase = gdk_touchpad_event_get_gesture_phase(event);
    if (phase == GDK_TOUCHPAD_GESTURE_PHASE_BEGIN) {
        const GdkModifierType mods = gdk_event_get_modifier_state(event);
        if (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) {
            return FALSE;
        }
        return self->handle_three_finger_begin();
    }

    if (phase == GDK_TOUCHPAD_GESTURE_PHASE_UPDATE) {
        double dx = 0.0;
        double dy = 0.0;
        gdk_touchpad_event_get_deltas(event, &dx, &dy);
        return self->handle_three_finger_update(dx, dy);
    }

    if (phase == GDK_TOUCHPAD_GESTURE_PHASE_END || phase == GDK_TOUCHPAD_GESTURE_PHASE_CANCEL) {
        return self->handle_three_finger_end(phase == GDK_TOUCHPAD_GESTURE_PHASE_CANCEL);
    }

    return FALSE;
}

gboolean TrackpadGestures::handle_three_finger_begin()
{
    if (!can_handle_page_gesture()) {
        reset_three_finger_swipe_immediately();
        return FALSE;
    }

    // Flush any active morph-pill spring cleanly to 0 before probing, so if this
    // new 3-finger gesture turns out to be horizontal (e.g. compositor workspace switch),
    // the sidebar morph pill is never left frozen mid-air.
    reset_three_finger_swipe_immediately();
    m_three_finger_state = ThreeFingerSwipeState::Probing;
    m_three_finger_last_us = g_get_monotonic_time();
    // Never consume BEGIN so compositor 3-finger horizontal gestures are undisturbed
    return FALSE;
}

gboolean TrackpadGestures::handle_three_finger_update(double dx, double dy)
{
    if (m_three_finger_state == ThreeFingerSwipeState::RejectedHorizontal)
    {
        return FALSE;
    }

    if (m_three_finger_state == ThreeFingerSwipeState::Idle)
    {
        // Recover cleanly if a compositor delivered UPDATE without BEGIN (e.g., focus change mid-swipe).
        if (!can_handle_page_gesture()) {
            return FALSE;
        }
        reset_three_finger_swipe_immediately();
        m_three_finger_state = ThreeFingerSwipeState::Probing;
        m_three_finger_last_us = g_get_monotonic_time();
    }

    m_three_finger_acc_x += dx;
    m_three_finger_acc_y += dy;

    const gint64 now_us = g_get_monotonic_time();
    if (m_three_finger_last_us > 0) {
        const double dt = static_cast<double>(now_us - m_three_finger_last_us) / 1e6;
        if (dt > 0.001 && dt < 0.1) {
            const double inst_v = dy / dt;
            m_three_finger_vel_y = m_three_finger_vel_y * 0.5 + inst_v * 0.5;
        }
    }
    m_three_finger_last_us = now_us;

    if (m_three_finger_state == ThreeFingerSwipeState::Probing) {
        const double ax = std::abs(m_three_finger_acc_x);
        const double ay = std::abs(m_three_finger_acc_y);
        if (std::hypot(ax, ay) < kThreeFingerDeadzonePx) {
            return FALSE;
        }
        if (ay > ax * kThreeFingerVerticalRatio) {
            m_three_finger_state = ThreeFingerSwipeState::Active;
            cancel_active_swipe();
        } else if (ax >= kThreeFingerHorizontalRejectPx) {
            m_three_finger_state = ThreeFingerSwipeState::RejectedHorizontal;
            return FALSE;
        } else {
            return FALSE;
        }
    }

    if (!can_handle_page_gesture()) {
        reset_three_finger_swipe_immediately();
        return FALSE;
    }

    OrionWebviewTabView* otv = main_window_get_webview_tab_view(m_widgets.window);
    AdwTabView* adw_tv = otv ? orion_webview_tab_view_get_actual_view(otv) : nullptr;
    AdwTabPage* active_page = adw_tv ? adw_tab_view_get_selected_page(adw_tv) : nullptr;
    if (!adw_tv || !active_page) {
        return FALSE;
    }

    const int n_pages = adw_tab_view_get_n_pages(adw_tv);
    const int cur_pos = adw_tab_view_get_page_position(adw_tv, active_page);

    const double raw_p = m_three_finger_acc_y / kThreeFingerTabThresholdPx;
    const bool want_next = (raw_p > 0.0);
    const bool can_move = want_next ? (cur_pos + 1 < n_pages) : (cur_pos > 0);

    double progress = 0.0;
    if (can_move) {
        progress = std::clamp(raw_p, -1.0, 1.0);
    } else if (raw_p != 0.0) {
        progress = (kThreeFingerEdgeMaxProgress * raw_p) /
                   (kThreeFingerEdgeMaxProgress + std::abs(raw_p));
    }

    m_three_finger_progress = progress;
    main_window_set_tab_swipe_progress(m_widgets.window, progress);
    return TRUE;
}

gboolean TrackpadGestures::handle_three_finger_end(bool cancelled)
{
    if (m_three_finger_state != ThreeFingerSwipeState::Active) {
        m_three_finger_state = ThreeFingerSwipeState::Idle;
        return FALSE;
    }

    const double progress = m_three_finger_progress;
    const double vel_p = m_three_finger_vel_y / kThreeFingerTabThresholdPx;
    m_three_finger_state = ThreeFingerSwipeState::Idle;
    m_three_finger_acc_x = 0.0;
    m_three_finger_acc_y = 0.0;
    m_three_finger_vel_y = 0.0;
    m_three_finger_last_us = 0;

    bool committed = false;
    bool committed_next = false;

    if (!cancelled && can_handle_page_gesture()) {
        OrionWebviewTabView* otv = main_window_get_webview_tab_view(m_widgets.window);
        AdwTabView* adw_tv = otv ? orion_webview_tab_view_get_actual_view(otv) : nullptr;
        AdwTabPage* active_page = adw_tv ? adw_tab_view_get_selected_page(adw_tv) : nullptr;
        if (adw_tv && active_page) {
            const int n_pages = adw_tab_view_get_n_pages(adw_tv);
            const int cur_pos = adw_tab_view_get_page_position(adw_tv, active_page);
            const bool want_next = (progress > 0.0);
            const bool can_move = want_next ? (cur_pos + 1 < n_pages) : (cur_pos > 0);
            const bool fast_flick = std::abs(progress) >= kThreeFingerFlickMinProgress &&
                ((want_next && vel_p >= kThreeFingerFlickMinVelP) ||
                 (!want_next && vel_p <= -kThreeFingerFlickMinVelP));
            if (can_move && (std::abs(progress) >= kThreeFingerCommitProgress || fast_flick)) {
                const int next_pos = cur_pos + (want_next ? 1 : -1);
                if (AdwTabPage* target_page = adw_tab_view_get_nth_page(adw_tv, next_pos)) {
                    committed = true;
                    committed_next = want_next;
                    adw_tab_view_set_selected_page(adw_tv, target_page);
                }
            }
        }
    }

    if (committed) {
        // Seamless continuous flight: re-anchor progress relative to the newly selected tab
        // so the morph pill glides directly onto the target tab and settles cleanly to 0.
        const double handoff_p = committed_next ? (progress - 1.0) : (progress + 1.0);
        start_three_finger_spring(handoff_p, std::clamp(vel_p, -10.0, 10.0));
    } else {
        start_three_finger_spring(progress, std::clamp(vel_p * 0.35, -6.0, 6.0));
    }
    return TRUE;
}

void TrackpadGestures::stop_three_finger_spring()
{
    if (m_three_finger_tick_id != 0 && m_widgets.window) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(m_widgets.window), m_three_finger_tick_id);
    }
    m_three_finger_tick_id = 0;
    m_three_finger_spring_last_us = 0;
}

void TrackpadGestures::reset_three_finger_swipe_immediately()
{
    stop_three_finger_spring();
    m_three_finger_state = ThreeFingerSwipeState::Idle;
    m_three_finger_acc_x = 0.0;
    m_three_finger_acc_y = 0.0;
    m_three_finger_vel_y = 0.0;
    m_three_finger_last_us = 0;
    if (std::abs(m_three_finger_progress) > 0.001) {
        m_three_finger_progress = 0.0;
        if (m_widgets.window) {
            main_window_set_tab_swipe_progress(m_widgets.window, 0.0);
        }
    }
    m_three_finger_spring.snap(0.0f);
}

void TrackpadGestures::start_three_finger_spring(double start_progress, double initial_vel_p)
{
    stop_three_finger_spring();
    if (m_disposed || !m_widgets.window) return;

    if (std::abs(start_progress) < 0.002 && std::abs(initial_vel_p) < 0.02) {
        m_three_finger_progress = 0.0;
        m_three_finger_spring.snap(0.0f);
        main_window_set_tab_swipe_progress(m_widgets.window, 0.0);
        return;
    }

    m_three_finger_progress = start_progress;
    m_three_finger_spring.snap(static_cast<float>(start_progress));
    m_three_finger_spring.velocity = static_cast<float>(initial_vel_p);
    m_three_finger_spring.set_target(0.0f, kThreeFingerSpringConfig);
    m_three_finger_spring_last_us = 0;
    main_window_set_tab_swipe_progress(m_widgets.window, start_progress);

    m_three_finger_tick_id = gtk_widget_add_tick_callback(
        GTK_WIDGET(m_widgets.window),
        on_three_finger_spring_tick,
        this,
        nullptr);
}

gboolean TrackpadGestures::on_three_finger_spring_tick(
    GtkWidget* /*widget*/, GdkFrameClock* frame_clock, gpointer user_data)
{
    auto* self = static_cast<TrackpadGestures*>(user_data);
    if (self->m_disposed || !self->m_widgets.window ||
        self->m_three_finger_state == ThreeFingerSwipeState::Active)
    {
        self->m_three_finger_tick_id = 0;
        self->m_three_finger_spring_last_us = 0;
        return G_SOURCE_REMOVE;
    }

    const gint64 now_us = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->m_three_finger_spring_last_us == 0) {
        self->m_three_finger_spring_last_us = now_us;
        return G_SOURCE_CONTINUE;
    }

    const float dt = std::clamp(
        static_cast<float>(now_us - self->m_three_finger_spring_last_us) / 1e6f,
        0.0005f, 0.05f);
    self->m_three_finger_spring_last_us = now_us;

    self->m_three_finger_spring.step(dt);
    if (self->m_three_finger_spring.is_settled(0.002f, 0.02f)) {
        self->m_three_finger_spring.snap(0.0f);
        self->m_three_finger_progress = 0.0;
        main_window_set_tab_swipe_progress(self->m_widgets.window, 0.0);
        self->m_three_finger_tick_id = 0;
        self->m_three_finger_spring_last_us = 0;
        return G_SOURCE_REMOVE;
    }

    self->m_three_finger_progress = static_cast<double>(self->m_three_finger_spring.value);
    main_window_set_tab_swipe_progress(self->m_widgets.window, self->m_three_finger_progress);
    return G_SOURCE_CONTINUE;
}

} // namespace orion::gtk
