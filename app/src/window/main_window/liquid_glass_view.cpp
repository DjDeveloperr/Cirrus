#include "liquid_glass_view.h"
#include "libglass.h"
#include "util/image_util.h"
#include "util/power_efficiency.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

struct _OrionLiquidGlassView {
    GtkWidget parent_instance;

    GtkWidget* content;
    GtkWidget* top_bar;

    gboolean extend_content_to_top_edge;
    double overscroll_x;
    double overscroll_y;
    double pinch_scale;
    gboolean overview_transition;
    GdkRGBA overscroll_top_bg;
    GdkRGBA overscroll_bottom_bg;
    GdkRGBA overscroll_side_bg;
    gboolean has_overscroll_top_bg;
    gboolean has_overscroll_bottom_bg;
    gboolean has_overscroll_side_bg;

    GdkRGBA bar_bg;
    GdkRGBA bar_bg_start;
    GdkRGBA bar_bg_target;
    gboolean has_bar_bg;
    gint64 bar_anim_start_us;
    guint bar_anim_tick_id;

    float last_reported_bar_h;
    cirrus::power::ListenerId power_listener_id;

    GdkTexture* toolbar_blur_texture;
    uint64_t bar_blur_fingerprint;
    gint64 last_bar_blur_render_us;
    guint bar_blur_settle_timer_id;
    float toolbar_blur_w;
    float toolbar_blur_h;
    gboolean toolbar_blur_dark;
    int toolbar_blur_scale_factor;
};

enum {
    PROP_0,
    PROP_CONTENT,
    PROP_TOP_BAR,
    PROP_EXTEND_CONTENT_TO_TOP_EDGE,
    N_PROPS,
};

enum {
    SIG_BAR_HEIGHT_CHANGED,
    N_SIGNALS,
};

static GParamSpec* properties[N_PROPS] = {nullptr};
static guint signals[N_SIGNALS] = {0};

G_DEFINE_TYPE(OrionLiquidGlassView, orion_liquid_glass_view, GTK_TYPE_WIDGET)

namespace {

// Builds a saturation color matrix matching Spotlight's saturate_color(c, amount)
// (Rec. 709 luma weights: 0.2126, 0.7152, 0.0722)
graphene_matrix_t
make_saturation_matrix(float amount)
{
    const float inv = 1.0f - amount;
    const float r = 0.2126f * inv;
    const float g = 0.7152f * inv;
    const float b = 0.0722f * inv;

    const float vals[16] = {
        r + amount, r,          r,          0.0f,
        g,          g + amount, g,          0.0f,
        b,          b,          b + amount, 0.0f,
        0.0f,       0.0f,       0.0f,       1.0f,
    };
    graphene_matrix_t m;
    graphene_matrix_init_from_float(&m, vals);
    return m;
}

// Measures a widget's own border-box in ancestor coordinates without including
// mapped child GtkPopovers (unlike gtk_widget_compute_bounds, which unions popup bounds).
bool
compute_widget_own_rect(GtkWidget* widget, GtkWidget* ancestor, graphene_rect_t* out_rect, float pad_x = 0.0f)
{
    if (!widget || !ancestor || !out_rect) {
        return false;
    }
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) {
        return false;
    }
    const graphene_point_t zero = GRAPHENE_POINT_INIT(0.0f, 0.0f);
    graphene_point_t origin{};
    if (!gtk_widget_compute_point(widget, ancestor, &zero, &origin)) {
        return false;
    }
    *out_rect = GRAPHENE_RECT_INIT(origin.x - pad_x, origin.y, w + pad_x * 2.0f, h);
    return true;
}

// Finds the effective visible height of the top bar (tracking GtkRevealer child animations cleanly)
float
compute_visible_top_bar_height(OrionLiquidGlassView* self)
{
    if (!self->top_bar || !gtk_widget_should_layout(self->top_bar) || !gtk_widget_get_mapped(self->top_bar)) {
        return 0.0f;
    }

    // If top_bar is a GtkOverlay wrapping a GtkRevealer (as in main_window.blp), inspect the
    // revealer's actual allocated bounds so slide-in/slide-out animations shrink the glass seamlessly.
    GtkWidget* probe = self->top_bar;
    for (GtkWidget* child = gtk_widget_get_first_child(self->top_bar);
         child != nullptr;
         child = gtk_widget_get_next_sibling(child)) {
        if (GTK_IS_REVEALER(child)) {
            if (!gtk_revealer_get_child_revealed(GTK_REVEALER(child)) &&
                !gtk_revealer_get_reveal_child(GTK_REVEALER(child))) {
                return 0.0f;
            }
            probe = child;
            break;
        }
    }

    graphene_rect_t bounds{};
    if (!compute_widget_own_rect(probe, GTK_WIDGET(self), &bounds)) {
        return 0.0f;
    }
    return std::max(0.0f, bounds.origin.y + bounds.size.height);
}

bool
is_dark_theme_active(GtkWidget* widget)
{
    AdwStyleManager* mgr = adw_style_manager_get_default();
    if (mgr && adw_style_manager_get_dark(mgr)) {
        return true;
    }
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && GTK_IS_WIDGET(root) && gtk_widget_has_css_class(GTK_WIDGET(root), "orion-dark")) {
        return true;
    }
    return false;
}

void
maybe_emit_bar_height_changed(OrionLiquidGlassView* self, float bar_h)
{
    float rounded = std::round(bar_h);
    if (std::abs(rounded - self->last_reported_bar_h) >= 1.0f) {
        self->last_reported_bar_h = rounded;
        g_signal_emit(self, signals[SIG_BAR_HEIGHT_CHANGED], 0, rounded);
    }
}

GtkOverlay*
find_content_overlay(GtkWidget* content)
{
    if (!content) return nullptr;
    if (GTK_IS_OVERLAY(content)) {
        return GTK_OVERLAY(content);
    }
    for (GtkWidget* ch = gtk_widget_get_first_child(content);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (GTK_IS_OVERLAY(ch)) {
            return GTK_OVERLAY(ch);
        }
    }
    return nullptr;
}

float
get_pill_scale(GtkWidget* widget)
{
    if (!widget) return 1.0f;
    gpointer raw = g_object_get_data(G_OBJECT(widget), "orion-pill-scale");
    if (!raw) return 1.0f;
    int milli = GPOINTER_TO_INT(raw);
    return std::clamp(static_cast<float>(milli) / 1000.0f, 0.25f, 1.40f);
}

float
get_pill_tx(GtkWidget* widget)
{
    if (!widget) return 0.0f;
    gpointer raw = g_object_get_data(G_OBJECT(widget), "orion-pill-tx");
    if (!raw) return 0.0f;
    int milli = GPOINTER_TO_INT(raw);
    return std::clamp(static_cast<float>(milli) / 1000.0f, -300.0f, 300.0f);
}

// Clean matte Cirrus capsule renderer for solid-bar fallback (zero glossy plastic sheen).
void
append_matte_toolbar_pill(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    bool dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f) {
        return;
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Subtle flat matte smoked fill matching Cirrus dark/light toolbar capsules
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        const GdkRGBA fill = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.085f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.048f};
        gtk_snapshot_append_color(snapshot, &fill, rect);
    }
    gtk_snapshot_pop(snapshot);

    // 2. Whisper-subtle uniform 1px matte hairline border (no bright top sheen)
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.10f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.055f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }
}

constexpr float kToolbarStripScale = 0.5f;
constexpr gint64 kBarBlurMinRenderIntervalUs = 50000; // 50ms = max 20Hz during continuous scroll/video
constexpr guint kBarBlurSettleDelayMs = 65;

void
cancel_bar_blur_settle_timer(OrionLiquidGlassView* self)
{
    if (self->bar_blur_settle_timer_id != 0) {
        g_source_remove(self->bar_blur_settle_timer_id);
        self->bar_blur_settle_timer_id = 0;
    }
}

gboolean
on_bar_blur_settle_timeout(gpointer user_data)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(user_data);
    self->bar_blur_settle_timer_id = 0;
    if (gtk_widget_get_mapped(GTK_WIDGET(self))) {
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
    return G_SOURCE_REMOVE;
}

void
clear_toolbar_blur_cache(OrionLiquidGlassView* self)
{
    cancel_bar_blur_settle_timer(self);
    g_clear_object(&self->toolbar_blur_texture);
    self->bar_blur_fingerprint = 0;
    self->last_bar_blur_render_us = 0;
    self->toolbar_blur_w = 0.0f;
    self->toolbar_blur_h = 0.0f;
    self->toolbar_blur_dark = FALSE;
    self->toolbar_blur_scale_factor = 0;
}

inline void
fnv1a_mix_u64(uint64_t& h, uint64_t v)
{
    h ^= v;
    h *= 1099511628211ULL;
}

inline void
fnv1a_mix_i32(uint64_t& h, int32_t v)
{
    fnv1a_mix_u64(h, static_cast<uint64_t>(static_cast<uint32_t>(v)));
}

inline int32_t
quantize_half_px(float v)
{
    return static_cast<int32_t>(std::lround(v * 2.0f));
}

bool
rects_intersect(const graphene_rect_t& a, const graphene_rect_t& b)
{
    return (a.origin.x < b.origin.x + b.size.width) &&
           (b.origin.x < a.origin.x + a.size.width) &&
           (a.origin.y < b.origin.y + b.size.height) &&
           (b.origin.y < a.origin.y + a.size.height);
}

void
hash_render_node_region(
    GskRenderNode* node,
    const graphene_rect_t* region,
    uint64_t& h,
    int depth,
    int& visited)
{
    if (!node || depth > 24 || visited >= 96) {
        return;
    }

    graphene_rect_t bounds{};
    gsk_render_node_get_bounds(node, &bounds);
    if (region != nullptr && !rects_intersect(bounds, *region)) {
        return;
    }

    ++visited;
    const GskRenderNodeType type = gsk_render_node_get_node_type(node);
    fnv1a_mix_u64(h, static_cast<uint64_t>(type));
    fnv1a_mix_i32(h, quantize_half_px(bounds.origin.x));
    fnv1a_mix_i32(h, quantize_half_px(bounds.origin.y));
    fnv1a_mix_i32(h, quantize_half_px(bounds.size.width));
    fnv1a_mix_i32(h, quantize_half_px(bounds.size.height));

    switch (type) {
        case GSK_CONTAINER_NODE: {
            const guint n = gsk_container_node_get_n_children(node);
            fnv1a_mix_u64(h, static_cast<uint64_t>(n));
            for (guint i = 0; i < n && visited < 96; ++i) {
                hash_render_node_region(
                    gsk_container_node_get_child(node, i), region, h, depth + 1, visited);
            }
            break;
        }
        case GSK_TRANSFORM_NODE: {
            GskTransform* xf = gsk_transform_node_get_transform(node);
            const graphene_rect_t* child_region = region;
            graphene_rect_t translated_region{};
            if (xf) {
                const GskTransformCategory cat = gsk_transform_get_category(xf);
                if (cat == GSK_TRANSFORM_CATEGORY_2D_TRANSLATE) {
                    float dx = 0.0f;
                    float dy = 0.0f;
                    gsk_transform_to_translate(xf, &dx, &dy);
                    fnv1a_mix_i32(h, quantize_half_px(dx));
                    fnv1a_mix_i32(h, quantize_half_px(dy));
                    if (region != nullptr) {
                        translated_region = GRAPHENE_RECT_INIT(
                            region->origin.x - dx,
                            region->origin.y - dy,
                            region->size.width,
                            region->size.height);
                        child_region = &translated_region;
                    }
                } else if (cat != GSK_TRANSFORM_CATEGORY_IDENTITY) {
                    graphene_matrix_t m;
                    gsk_transform_to_matrix(xf, &m);
                    float vals[16];
                    graphene_matrix_to_float(&m, vals);
                    for (int i = 0; i < 16; ++i) {
                        fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(vals[i] * 1000.0f)));
                    }
                    child_region = nullptr;
                }
            }
            hash_render_node_region(
                gsk_transform_node_get_child(node), child_region, h, depth + 1, visited);
            break;
        }
        case GSK_CLIP_NODE:
            hash_render_node_region(gsk_clip_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_ROUNDED_CLIP_NODE:
            hash_render_node_region(gsk_rounded_clip_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_OPACITY_NODE:
            fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(gsk_opacity_node_get_opacity(node) * 1000.0f)));
            hash_render_node_region(gsk_opacity_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_COLOR_MATRIX_NODE:
            hash_render_node_region(gsk_color_matrix_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_BLUR_NODE:
            fnv1a_mix_i32(h, quantize_half_px(gsk_blur_node_get_radius(node)));
            hash_render_node_region(gsk_blur_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_SHADOW_NODE:
            hash_render_node_region(gsk_shadow_node_get_child(node), region, h, depth + 1, visited);
            break;
        case GSK_TEXTURE_NODE: {
            GdkTexture* tex = gsk_texture_node_get_texture(node);
            fnv1a_mix_u64(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tex)));
            if (tex) {
                fnv1a_mix_i32(h, gdk_texture_get_width(tex));
                fnv1a_mix_i32(h, gdk_texture_get_height(tex));
            }
            break;
        }
        case GSK_TEXTURE_SCALE_NODE: {
            GdkTexture* tex = gsk_texture_scale_node_get_texture(node);
            fnv1a_mix_u64(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tex)));
            if (tex) {
                fnv1a_mix_i32(h, gdk_texture_get_width(tex));
                fnv1a_mix_i32(h, gdk_texture_get_height(tex));
            }
            break;
        }
        case GSK_COLOR_NODE: {
            const GdkRGBA* c = gsk_color_node_get_color(node);
            if (c) {
                fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->red * 255.0f)));
                fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->green * 255.0f)));
                fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->blue * 255.0f)));
                fnv1a_mix_i32(h, static_cast<int32_t>(std::lround(c->alpha * 255.0f)));
            }
            break;
        }
        default:
            fnv1a_mix_u64(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(node)));
            break;
    }
}

uint64_t
compute_backdrop_fingerprint(GskRenderNode* node, const graphene_rect_t* region)
{
    if (!node) {
        return 0;
    }
    uint64_t h = 14695981039346656037ULL;
    int visited = 0;
    hash_render_node_region(node, region, h, 0, visited);
    if (visited == 0) {
        return 0;
    }
    return h == 0 ? 1ULL : h;
}

bool
update_overscroll_edge_slot(GdkRGBA& slot, gboolean& has_slot, const GdkRGBA* color)
{
    if (!color) {
        if (has_slot) {
            has_slot = FALSE;
            return true;
        }
        return false;
    }
    if (has_slot &&
        std::abs(slot.red - color->red) < 0.002f &&
        std::abs(slot.green - color->green) < 0.002f &&
        std::abs(slot.blue - color->blue) < 0.002f &&
        std::abs(slot.alpha - color->alpha) < 0.002f) {
        return false;
    }
    slot = *color;
    has_slot = TRUE;
    return true;
}

GskRenderNode*
build_toolbar_strip_blur_node(
    GskRenderNode* backdrop_node,
    float sw,
    float sh,
    bool bar_dark)
{
    if (!backdrop_node || sw <= 1.0f || sh <= 1.0f) {
        return nullptr;
    }

    const graphene_rect_t tex_bounds = GRAPHENE_RECT_INIT(0.0f, 0.0f, sw, sh);
    const float pad_scaled = 16.0f; // 32 logical px * 0.5
    const graphene_rect_t pad_scaled_rect = GRAPHENE_RECT_INIT(
        -pad_scaled, -pad_scaled, sw + pad_scaled * 2.0f, sh + pad_scaled * 2.0f);
    const GdkRGBA floor_bg = bar_dark
        ? GdkRGBA{0.07f, 0.07f, 0.08f, 1.0f}
        : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

    GtkSnapshot* strip_snap = gtk_snapshot_new();
    gtk_snapshot_push_clip(strip_snap, &tex_bounds);
    {
        const graphene_matrix_t sat = make_saturation_matrix(bar_dark ? 1.24f : 1.18f);
        const graphene_vec4_t zero_offset = *graphene_vec4_zero();
        gtk_snapshot_push_color_matrix(strip_snap, &sat, &zero_offset);
        gtk_snapshot_push_blur(strip_snap, 18.0 * static_cast<double>(kToolbarStripScale));

        gtk_snapshot_append_color(strip_snap, &floor_bg, &pad_scaled_rect);

        gtk_snapshot_save(strip_snap);
        gtk_snapshot_scale(strip_snap, kToolbarStripScale, kToolbarStripScale);
        const graphene_rect_t clip_logical = GRAPHENE_RECT_INIT(
            0.0f, 0.0f, sw / kToolbarStripScale, (sh + pad_scaled) / kToolbarStripScale);
        gtk_snapshot_push_clip(strip_snap, &clip_logical);
        gtk_snapshot_append_node(strip_snap, backdrop_node);
        gtk_snapshot_pop(strip_snap);
        gtk_snapshot_restore(strip_snap);

        gtk_snapshot_pop(strip_snap); // blur
        gtk_snapshot_pop(strip_snap); // color matrix
    }
    gtk_snapshot_pop(strip_snap); // clip

    return gtk_snapshot_free_to_node(strip_snap);
}

// True Cirrus floating Liquid Glass toolbar capsule: samples a single shared
// 0.5x downscaled GPU frosted top-strip texture (or node fallback) instead of running a
// separate full-resolution blur pass for every toolbar pill.
void
append_toolbar_liquid_glass_pill(
    GtkSnapshot* snapshot,
    GdkTexture* shared_blur_tex,
    GskRenderNode* shared_blur_node,
    const graphene_rect_t* blur_draw_rect,
    const graphene_rect_t* rect,
    float radius,
    bool dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f) {
        return;
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Soft ambient elevation shadow so floating glass pills lift cleanly over scrolled content
    {
        const GdkRGBA shadow_col = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.22f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.09f};
        gtk_snapshot_append_outset_shadow(
            snapshot,
            &rrect,
            &shadow_col,
            0.0f,
            1.5f,
            0.0f,
            8.0f);
    }

    // 2. Frosted matte glass interior sampling the shared 0.5x blurred top-strip
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        if (shared_blur_tex && blur_draw_rect) {
            gtk_snapshot_append_texture(snapshot, shared_blur_tex, blur_draw_rect);
        } else if (shared_blur_node) {
            gtk_snapshot_save(snapshot);
            gtk_snapshot_scale(snapshot, 1.0f / kToolbarStripScale, 1.0f / kToolbarStripScale);
            gtk_snapshot_append_node(snapshot, shared_blur_node);
            gtk_snapshot_restore(snapshot);
        }

        // Clean matte translucent smoked tint (luminous pearl-white in Light Mode, smoked obsidian in Dark Mode)
        const GdkRGBA tint = dark
            ? GdkRGBA{0.11f, 0.11f, 0.13f, 0.56f}
            : GdkRGBA{0.992f, 0.994f, 1.00f, 0.80f};
        gtk_snapshot_append_color(snapshot, &tint, rect);
    }
    gtk_snapshot_pop(snapshot);

    // 3. Crisp uniform 1px matte hairline rim
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.14f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.085f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }
}

// Frosted matte capsule renderer for floating gesture pills (side-swipe, pull-to-refresh, zoom HUD).
// Runs its blur pass at 0.5x resolution (4x fewer blur pixels at 120-240 Hz gesture rates).
void
append_liquid_glass_pill(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    bool dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f || opacity <= 0.005f) {
        return;
    }

    const bool push_op = (opacity < 0.999f);
    if (push_op) {
        gtk_snapshot_push_opacity(snapshot, std::clamp(opacity, 0.0f, 1.0f));
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Soft matte elevation shadow
    {
        const GdkRGBA shadow_col = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.24f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.10f};
        gtk_snapshot_append_outset_shadow(
            snapshot,
            &rrect,
            &shadow_col,
            0.0f,
            2.0f,
            0.0f,
            10.0f);
    }

    // 2. Rounded frosted matte glass interior sampling live webpage behind the pill at 0.5x scale
    //    (on battery / power-save, skip the blur FBO and render crisp matte tinted glass)
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        if (!cirrus::power::should_save_power()) {
            const float pad = 36.0f;
            const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(
                rect->origin.x - pad,
                rect->origin.y - pad,
                rect->size.width + pad * 2.0f,
                rect->size.height + pad * 2.0f);
            const GdkRGBA floor_bg = dark
                ? GdkRGBA{0.08f, 0.08f, 0.09f, 1.0f}
                : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

            const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.15f : 1.10f);
            const graphene_vec4_t zero_offset = *graphene_vec4_zero();
            gtk_snapshot_save(snapshot);
            gtk_snapshot_scale(snapshot, 2.0f, 2.0f);
            gtk_snapshot_push_color_matrix(snapshot, &sat, &zero_offset);
            gtk_snapshot_push_blur(snapshot, 10.0);
            gtk_snapshot_scale(snapshot, 0.5f, 0.5f);

            gtk_snapshot_append_color(snapshot, &floor_bg, &pad_rect);
            if (bg_node && viewport_w > 1.0f && viewport_h > 1.0f) {
                gtk_snapshot_push_clip(snapshot, &pad_rect);
                gtk_snapshot_append_node(snapshot, bg_node);
                gtk_snapshot_pop(snapshot);
            }

            gtk_snapshot_pop(snapshot); // blur
            gtk_snapshot_pop(snapshot); // color matrix
            gtk_snapshot_restore(snapshot);

            // Clean matte smoked tint (no glossy top sheen gradient)
            const GdkRGBA tint = dark
                ? GdkRGBA{0.10f, 0.10f, 0.12f, 0.74f}
                : GdkRGBA{0.98f, 0.98f, 0.99f, 0.82f};
            gtk_snapshot_append_color(snapshot, &tint, rect);
        } else {
            const GdkRGBA power_save_tint = dark
                ? GdkRGBA{0.11f, 0.11f, 0.13f, 0.92f}
                : GdkRGBA{0.98f, 0.98f, 0.99f, 0.94f};
            gtk_snapshot_append_color(snapshot, &power_save_tint, rect);
        }
    }
    gtk_snapshot_pop(snapshot);

    // 3. Subtle uniform 1px matte hairline rim
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.12f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.09f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }

    if (push_op) {
        gtk_snapshot_pop(snapshot);
    }
}

bool
has_visible_child(GtkWidget* container)
{
    for (GtkWidget* ch = gtk_widget_get_first_child(container);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (gtk_widget_get_visible(ch) && gtk_widget_get_mapped(ch)) {
            return true;
        }
    }
    return false;
}

bool
has_ancestor_with_css_class(GtkWidget* w, const char* css_class)
{
    for (GtkWidget* p = w ? gtk_widget_get_parent(w) : nullptr;
         p != nullptr;
         p = gtk_widget_get_parent(p)) {
        if (gtk_widget_has_css_class(p, css_class)) {
            return true;
        }
    }
    return false;
}

bool
is_toolbar_glass_pill(GtkWidget* w)
{
    const char* name = gtk_widget_get_name(w);
    if (name) {
        // Match address_and_search (the zero-padding GtkOverlay wrapping #address-entry)
        // so the glass capsule aligns flush with #address-entry's full outer border-box
        // rather than its padded inner GtkText content-box.
        // In Compact Tabs mode, .orion-compact-active-tab styles the active URL tab directly
        // via CSS so we skip double-painting a separate capsule behind it.
        if (std::strcmp(name, "show-sidebar") == 0) {
            return true;
        }
        if (std::strcmp(name, "address_and_search") == 0) {
            return !has_ancestor_with_css_class(w, "orion-compact-active-tab");
        }
    }
    if (gtk_widget_has_css_class(w, "orion-nav-cluster") ||
        gtk_widget_has_css_class(w, "orion-toolbar-actions")) {
        return has_visible_child(w);
    }
    return false;
}

void
render_toolbar_glass_pills_recursive(
    GtkWidget* node,
    GtkWidget* view_widget,
    GtkSnapshot* snapshot,
    GdkTexture* shared_blur_tex,
    GskRenderNode* shared_blur_node,
    const graphene_rect_t* blur_draw_rect,
    bool bar_dark,
    bool use_frosted_glass)
{
    if (!node || !gtk_widget_get_visible(node) || !gtk_widget_get_mapped(node)) {
        return;
    }
    if (is_toolbar_glass_pill(node)) {
        const float pad_x =
            (gtk_widget_has_css_class(node, "orion-nav-cluster") ||
             (gtk_widget_has_css_class(node, "orion-toolbar-actions") &&
              !gtk_widget_has_css_class(node, "orion-menu-pill")))
            ? 2.0f
            : 0.0f;
        graphene_rect_t pill_rect{};
        if (compute_widget_own_rect(node, view_widget, &pill_rect, pad_x) &&
            pill_rect.size.width > 4.0f && pill_rect.size.height > 4.0f) {
            const float radius = std::min(pill_rect.size.width, pill_rect.size.height) * 0.5f;
            if (use_frosted_glass && (shared_blur_tex || shared_blur_node)) {
                append_toolbar_liquid_glass_pill(
                    snapshot, shared_blur_tex, shared_blur_node, blur_draw_rect, &pill_rect, radius, bar_dark);
            } else {
                append_matte_toolbar_pill(snapshot, &pill_rect, radius, bar_dark);
            }
        }
        return; // Don't double-paint nested children of a pill
    }
    for (GtkWidget* ch = gtk_widget_get_first_child(node);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        render_toolbar_glass_pills_recursive(
            ch, view_widget, snapshot, shared_blur_tex, shared_blur_node, blur_draw_rect, bar_dark, use_frosted_glass);
    }
}

bool
rgba_is_dark(const GdkRGBA& c)
{
    const float luma = 0.2126f * c.red + 0.7152f * c.green + 0.0722f * c.blue;
    return luma < 0.50f;
}

void
sync_top_bar_contrast_class(OrionLiquidGlassView* self, bool bar_dark)
{
    if (!self->top_bar) return;
    if (bar_dark) {
        if (gtk_widget_has_css_class(self->top_bar, "orion-bar-light")) {
            gtk_widget_remove_css_class(self->top_bar, "orion-bar-light");
        }
        if (!gtk_widget_has_css_class(self->top_bar, "orion-bar-dark")) {
            gtk_widget_add_css_class(self->top_bar, "orion-bar-dark");
        }
    } else {
        if (gtk_widget_has_css_class(self->top_bar, "orion-bar-dark")) {
            gtk_widget_remove_css_class(self->top_bar, "orion-bar-dark");
        }
        if (!gtk_widget_has_css_class(self->top_bar, "orion-bar-light")) {
            gtk_widget_add_css_class(self->top_bar, "orion-bar-light");
        }
    }
}

GdkRGBA
effective_default_bar_bg(GtkWidget* widget)
{
    return is_dark_theme_active(widget)
        ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
        : GdkRGBA{1.0f, 1.0f, 1.0f, 1.0f};
}

constexpr gint64 kBarColorAnimDurationUs = 75000; // 75ms crisp real-time Safari header tint glide

gboolean
on_bar_color_anim_tick(GtkWidget* widget, GdkFrameClock* frame_clock, gpointer /*user_data*/)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    const gint64 now = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->bar_anim_start_us == 0) {
        self->bar_anim_start_us = now;
    }
    const double raw_t = std::clamp(
        static_cast<double>(now - self->bar_anim_start_us) / static_cast<double>(kBarColorAnimDurationUs),
        0.0, 1.0);
    const double inv = 1.0 - raw_t;
    const float t = static_cast<float>(1.0 - inv * inv * inv); // ease-out cubic

    self->bar_bg.red   = self->bar_bg_start.red   + (self->bar_bg_target.red   - self->bar_bg_start.red)   * t;
    self->bar_bg.green = self->bar_bg_start.green + (self->bar_bg_target.green - self->bar_bg_start.green) * t;
    self->bar_bg.blue  = self->bar_bg_start.blue  + (self->bar_bg_target.blue  - self->bar_bg_start.blue)  * t;
    self->bar_bg.alpha = 1.0f;

    gtk_widget_queue_draw(widget);

    if (raw_t >= 1.0) {
        self->bar_bg = self->bar_bg_target;
        self->bar_anim_tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

} // namespace

static void
orion_liquid_glass_view_measure(
    GtkWidget* widget,
    GtkOrientation orientation,
    int for_size,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    int content_min = 0, content_nat = 0;
    int top_min = 0, top_nat = 0;

    if (self->content && gtk_widget_should_layout(self->content)) {
        gtk_widget_measure(self->content, orientation, for_size, &content_min, &content_nat, nullptr, nullptr);
    }
    if (self->top_bar && gtk_widget_should_layout(self->top_bar)) {
        gtk_widget_measure(self->top_bar, orientation, for_size, &top_min, &top_nat, nullptr, nullptr);
    }

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = std::max(content_min, top_min);
        *natural = std::max(content_nat, top_nat);
    } else {
        *minimum = content_min + top_min;
        *natural = content_nat + top_nat;
    }

    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
orion_liquid_glass_view_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    int top_height = 0;

    if (self->top_bar && gtk_widget_should_layout(self->top_bar)) {
        int top_min = 0, top_nat = 0;
        gtk_widget_measure(self->top_bar, GTK_ORIENTATION_VERTICAL, width, &top_min, &top_nat, nullptr, nullptr);
        top_height = std::clamp(top_nat, top_min, std::max(height, top_min));

        GtkAllocation top_alloc = {0, 0, width, top_height};
        gtk_widget_size_allocate(self->top_bar, &top_alloc, -1);
    }

    if (self->content && gtk_widget_should_layout(self->content)) {
        // Full-bleed viewport: offscreen/scrolled webpage content passes directly underneath
        // each individual floating Liquid Glass toolbar control (zero full-bar blur strip!).
        const int content_y = self->extend_content_to_top_edge
            ? 0
            : std::clamp(top_height, 0, height);
        GtkAllocation content_alloc = {
            0,
            content_y,
            width,
            std::max(0, height - content_y),
        };
        gtk_widget_size_allocate(self->content, &content_alloc, baseline);
    }

    const float visible_h = static_cast<float>(top_height);
    maybe_emit_bar_height_changed(self, visible_h);
}

static void
orion_liquid_glass_view_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }

    const bool dark = is_dark_theme_active(widget);
    const bool is_pinching = (self->pinch_scale < 0.999);
    const float pinch_s = static_cast<float>(std::clamp(self->pinch_scale, 0.85, 1.0));
    if (is_pinching) {
        // Pure lightweight GPU scale over solid dark backdrop (zero offscreen rounded-mask stall!)
        const GdkRGBA overview_bg = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
            : GdkRGBA{0.96f, 0.96f, 0.97f, 1.0f};
        const graphene_rect_t full_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
        gtk_snapshot_append_color(snapshot, &overview_bg, &full_rect);

        const graphene_point_t center = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f);
        const graphene_point_t neg_center = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_save(snapshot);
        gtk_snapshot_translate(snapshot, &center);
        gtk_snapshot_scale(snapshot, pinch_s, pinch_s);
        gtk_snapshot_translate(snapshot, &neg_center);
    }

    const bool has_overscroll = (std::abs(self->overscroll_x) > 0.05 || std::abs(self->overscroll_y) > 0.05);
    const float bar_h = compute_visible_top_bar_height(self);
    const float content_top = self->extend_content_to_top_edge ? 0.0f : bar_h;

    const GdkRGBA default_bg = effective_default_bar_bg(widget);
    const GdkRGBA active_bar_bg = (self->has_bar_bg || self->bar_anim_tick_id != 0)
        ? self->bar_bg
        : default_bg;
    const bool bar_dark = (self->has_bar_bg || self->bar_anim_tick_id != 0)
        ? rgba_is_dark(active_bar_bg)
        : dark;

    // Independent seamless page-matched edge colors behind rubberband overscroll
    // (top pull-down, bottom pull-up, left/right side-swipe; fallback gracefully to active_bar_bg/top_bg).
    const GdkRGBA top_bg = self->has_overscroll_top_bg ? self->overscroll_top_bg : active_bar_bg;
    const GdkRGBA bottom_bg = self->has_overscroll_bottom_bg ? self->overscroll_bottom_bg : top_bg;
    const GdkRGBA side_bg = self->has_overscroll_side_bg ? self->overscroll_side_bg : top_bg;

    const graphene_rect_t content_rect = GRAPHENE_RECT_INIT(
        0.0f, content_top, w, std::max(0.0f, h - content_top));

    // Locate page_content_overlay (which may be self->content or its direct child page_content_overlay inside page_content_box)
    GtkOverlay* content_overlay = find_content_overlay(self->content);
    GtkWidget* overlay_main_child = content_overlay ? gtk_overlay_get_child(content_overlay) : nullptr;

    auto is_visible_glass_overlay_child = [](GtkWidget* child, GtkWidget*& out_card_widget, float& out_opacity, float& out_scale) -> bool {
        out_card_widget = nullptr;
        out_opacity = 0.0f;
        out_scale = 1.0f;
        if (!child || !gtk_widget_get_visible(child) || !gtk_widget_get_mapped(child)) {
            return false;
        }
        if (gtk_widget_has_css_class(child, "orion-swipe-pill")) {
            float op = static_cast<float>(gtk_widget_get_opacity(child));
            if (op <= 0.005f) return false;
            out_card_widget = child;
            out_opacity = op;
            out_scale = get_pill_scale(child);
            return true;
        }
        if (GTK_IS_REVEALER(child) && g_strcmp0(gtk_widget_get_name(child), "zoom-hud-revealer") == 0) {
            GtkRevealer* rev = GTK_REVEALER(child);
            if (!gtk_revealer_get_reveal_child(rev) && !gtk_revealer_get_child_revealed(rev)) {
                return false;
            }
            GtkWidget* inner = gtk_revealer_get_child(rev);
            if (!inner || !gtk_widget_get_visible(inner) || !gtk_widget_get_mapped(inner)) return false;
            float op = static_cast<float>(gtk_widget_get_opacity(child) * gtk_widget_get_opacity(inner));
            if (op <= 0.005f) return false;
            out_card_widget = inner;
            out_opacity = op;
            out_scale = 1.0f;
            return true;
        }
        return false;
    };

    bool has_visible_glass_pill = false;
    if (content_overlay && overlay_main_child) {
        for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(content_overlay));
             ch != nullptr;
             ch = gtk_widget_get_next_sibling(ch)) {
            if (ch == overlay_main_child) continue;
            GtkWidget* card_w = nullptr;
            float op = 0.0f;
            float sc = 1.0f;
            if (is_visible_glass_overlay_child(ch, card_w, op, sc)) {
                has_visible_glass_pill = true;
                break;
            }
        }
    }

    GtkRoot* root = gtk_widget_get_root(widget);
    const bool high_contrast =
        (root && GTK_IS_WIDGET(root) && gtk_widget_has_css_class(GTK_WIDGET(root), "orion-hc"));
    const bool save_power = cirrus::power::should_save_power();
    const bool fast_transition = is_pinching || self->overview_transition;

    // 1. Capture live webpage content cleanly and build backdrop_node for per-control Liquid Glass
    GskRenderNode* backdrop_node = nullptr;
    if (self->content && gtk_widget_get_visible(self->content)) {
        if (!fast_transition && content_overlay && overlay_main_child && (has_overscroll || has_visible_glass_pill)) {
            // Prime GTK4's parent render-node cache for self->content before snapshotting overlay children directly
            {
                GtkSnapshot* prime_snap = gtk_snapshot_new();
                gtk_widget_snapshot_child(widget, self->content, prime_snap);
                if (GskRenderNode* prime_node = gtk_snapshot_free_to_node(prime_snap)) {
                    gsk_render_node_unref(prime_node);
                }
            }

            graphene_point_t overlay_origin = GRAPHENE_POINT_INIT(0.0f, content_top);
            const graphene_point_t zero_pt = GRAPHENE_POINT_INIT(0.0f, 0.0f);
            if (!gtk_widget_compute_point(GTK_WIDGET(content_overlay), widget, &zero_pt, &overlay_origin)) {
                overlay_origin = GRAPHENE_POINT_INIT(0.0f, content_top);
            }

            // Capture only the webpage subtree (overlay_main_child) in view coordinates
            GtkSnapshot* page_snap = gtk_snapshot_new();
            gtk_snapshot_save(page_snap);
            gtk_snapshot_translate(page_snap, &overlay_origin);
            gtk_widget_snapshot_child(GTK_WIDGET(content_overlay), overlay_main_child, page_snap);
            gtk_snapshot_restore(page_snap);
            GskRenderNode* content_node = gtk_snapshot_free_to_node(page_snap);

            // Build the composited webpage backdrop (with overscroll translation + multi-edge gap fills)
            GtkSnapshot* scene_snap = gtk_snapshot_new();
            if (has_overscroll) {
                const float offset_x = static_cast<float>(self->overscroll_x);
                const float offset_y = static_cast<float>(self->overscroll_y);
                const float content_h = std::max(0.0f, h - content_top);

                // First paint the full content rect using the dominant edge color so diagonal
                // overscroll never shows a 1px seam or corner flash.
                const GdkRGBA dominant_bg = (self->overscroll_y < -0.05)
                    ? bottom_bg
                    : ((std::abs(self->overscroll_x) > 0.05 && std::abs(self->overscroll_y) <= 0.05)
                           ? side_bg
                           : top_bg);
                gtk_snapshot_push_clip(scene_snap, &content_rect);
                gtk_snapshot_append_color(scene_snap, &dominant_bg, &content_rect);

                // Overpaint each revealed edge gutter with its exact matching edge color
                // (2px overlap under the translated content edge eliminates subpixel hairline seams).
                if (self->overscroll_y > 0.05) {
                    const graphene_rect_t top_gutter = GRAPHENE_RECT_INIT(
                        0.0f, content_top, w, offset_y + 2.0f);
                    gtk_snapshot_append_color(scene_snap, &top_bg, &top_gutter);
                }
                if (self->overscroll_y < -0.05) {
                    const graphene_rect_t bottom_gutter = GRAPHENE_RECT_INIT(
                        0.0f, h + offset_y - 2.0f, w, -offset_y + 2.0f);
                    gtk_snapshot_append_color(scene_snap, &bottom_bg, &bottom_gutter);
                }
                if (self->overscroll_x > 0.05) {
                    const graphene_rect_t left_gutter = GRAPHENE_RECT_INIT(
                        0.0f, content_top, offset_x + 2.0f, content_h);
                    gtk_snapshot_append_color(scene_snap, &side_bg, &left_gutter);
                }
                if (self->overscroll_x < -0.05) {
                    const graphene_rect_t right_gutter = GRAPHENE_RECT_INIT(
                        w + offset_x - 2.0f, content_top, -offset_x + 2.0f, content_h);
                    gtk_snapshot_append_color(scene_snap, &side_bg, &right_gutter);
                }

                if (content_node) {
                    const graphene_point_t delta = GRAPHENE_POINT_INIT(offset_x, offset_y);
                    gtk_snapshot_save(scene_snap);
                    gtk_snapshot_translate(scene_snap, &delta);
                    gtk_snapshot_append_node(scene_snap, content_node);
                    gtk_snapshot_restore(scene_snap);
                    gsk_render_node_unref(content_node);
                }
                gtk_snapshot_pop(scene_snap);
            } else if (content_node) {
                gtk_snapshot_append_node(scene_snap, content_node);
                gsk_render_node_unref(content_node);
            }

            backdrop_node = gtk_snapshot_free_to_node(scene_snap);
            if (backdrop_node) {
                gtk_snapshot_append_node(snapshot, backdrop_node);
            }

            // Composite overlay children (swipe pills, top-pinned pull-to-refresh, zoom HUD, link pill)
            // in un-translated overlay space with smooth GPU scale-up & real Liquid Glass refraction.
            for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(content_overlay));
                 ch != nullptr;
                 ch = gtk_widget_get_next_sibling(ch)) {
                if (ch == overlay_main_child || !gtk_widget_get_visible(ch)) {
                    continue;
                }

                GtkWidget* card_w = nullptr;
                float card_op = 0.0f;
                float card_scale = 1.0f;
                const bool is_glass_pill = is_visible_glass_overlay_child(ch, card_w, card_op, card_scale);

                graphene_rect_t pill_rect{};
                bool have_bounds = is_glass_pill &&
                                   gtk_widget_compute_bounds(card_w, widget, &pill_rect) &&
                                   pill_rect.size.width > 2.0f && pill_rect.size.height > 2.0f;
                const float pill_tx = is_glass_pill ? get_pill_tx(card_w) : 0.0f;
                const bool apply_tx = have_bounds && std::abs(pill_tx) > 0.05f;
                const bool apply_scale = have_bounds && std::abs(card_scale - 1.0f) > 0.003f;

                GskRenderNode* child_node = nullptr;
                if (is_glass_pill && GTK_IS_REVEALER(ch)) {
                    GtkSnapshot* ch_snap = gtk_snapshot_new();
                    gtk_widget_snapshot_child(GTK_WIDGET(content_overlay), ch, ch_snap);
                    child_node = gtk_snapshot_free_to_node(ch_snap);
                    if (!child_node) {
                        continue;
                    }
                    // Extract GtkRevealer's exact internal crossfade opacity from its GskOpacityNode
                    // so the frosted glass backdrop fades in and out in 1:1 lockstep with the HUD label.
                    float rev_op = 1.0f;
                    const GskRenderNode* cur = child_node;
                    for (int depth = 0; cur != nullptr && depth < 8; ++depth) {
                        const GskRenderNodeType type = gsk_render_node_get_node_type(cur);
                        if (type == GSK_OPACITY_NODE) {
                            rev_op *= gsk_opacity_node_get_opacity(cur);
                            cur = gsk_opacity_node_get_child(cur);
                        } else if (type == GSK_TRANSFORM_NODE) {
                            cur = gsk_transform_node_get_child(cur);
                        } else if (type == GSK_CLIP_NODE) {
                            cur = gsk_clip_node_get_child(cur);
                        } else if (type == GSK_DEBUG_NODE) {
                            cur = gsk_debug_node_get_child(cur);
                        } else if (type == GSK_CONTAINER_NODE && gsk_container_node_get_n_children(cur) == 1u) {
                            cur = gsk_container_node_get_child(cur, 0);
                        } else {
                            break;
                        }
                    }
                    card_op = std::clamp(rev_op, 0.0f, 1.0f);
                    if (card_op <= 0.005f) {
                        gsk_render_node_unref(child_node);
                        continue;
                    }
                }

                // Sample backdrop_node in un-transformed view coordinates using the pill's
                // exact screen-space drawn_rect so refracted webpage pixels stay aligned 1:1.
                if (!high_contrast && backdrop_node && have_bounds) {
                    const float eff_tx = apply_tx ? pill_tx : 0.0f;
                    const float eff_scale = apply_scale ? card_scale : 1.0f;
                    const float cx = pill_rect.origin.x + pill_rect.size.width * 0.5f;
                    const float cy = pill_rect.origin.y + pill_rect.size.height * 0.5f;
                    const float drawn_w = pill_rect.size.width * eff_scale;
                    const float drawn_h = pill_rect.size.height * eff_scale;
                    const graphene_rect_t drawn_rect = GRAPHENE_RECT_INIT(
                        cx + eff_tx - drawn_w * 0.5f,
                        cy - drawn_h * 0.5f,
                        drawn_w,
                        drawn_h);
                    const float radius = std::min(pill_rect.size.width, pill_rect.size.height) * 0.5f;
                    append_liquid_glass_pill(
                        snapshot, backdrop_node, w, h, &drawn_rect, radius * eff_scale, card_op, dark);
                }

                if (apply_tx || apply_scale) {
                    gtk_snapshot_save(snapshot);
                    if (apply_tx) {
                        const graphene_point_t tx_pt = GRAPHENE_POINT_INIT(pill_tx, 0.0f);
                        gtk_snapshot_translate(snapshot, &tx_pt);
                    }
                    if (apply_scale) {
                        const graphene_point_t center = GRAPHENE_POINT_INIT(
                            pill_rect.origin.x + pill_rect.size.width * 0.5f,
                            pill_rect.origin.y + pill_rect.size.height * 0.5f);
                        const graphene_point_t neg_center = GRAPHENE_POINT_INIT(-center.x, -center.y);
                        gtk_snapshot_translate(snapshot, &center);
                        gtk_snapshot_scale(snapshot, card_scale, card_scale);
                        gtk_snapshot_translate(snapshot, &neg_center);
                    }
                }

                gtk_snapshot_save(snapshot);
                gtk_snapshot_translate(snapshot, &overlay_origin);
                if (child_node) {
                    gtk_snapshot_append_node(snapshot, child_node);
                    gsk_render_node_unref(child_node);
                } else {
                    gtk_widget_snapshot_child(GTK_WIDGET(content_overlay), ch, snapshot);
                }
                gtk_snapshot_restore(snapshot);

                if (apply_tx || apply_scale) {
                    gtk_snapshot_restore(snapshot);
                }
            }
        } else if (!self->extend_content_to_top_edge || save_power || fast_transition) {
            // Direct scanout fast path: skip intermediate GskRenderNode wrapper so
            // GtkGraphicsOffload / pinch / Tab Overview transitions avoid offscreen blur passes.
            gtk_widget_snapshot_child(widget, self->content, snapshot);
        } else {
            // Fast path: no overscroll and no gesture pills visible
            GtkSnapshot* content_snap = gtk_snapshot_new();
            gtk_widget_snapshot_child(widget, self->content, content_snap);
            backdrop_node = gtk_snapshot_free_to_node(content_snap);
            if (backdrop_node) {
                gtk_snapshot_append_node(snapshot, backdrop_node);
            }
        }
    }

    // 2. Floating Cirrus Liquid Glass toolbar (true live scroll-under when
    //    extend_content_to_top_edge is active, or crisp pure-white Light Mode tab chrome
    //    in Normal / Compact tab layouts so the tab bar stays white with soft gray tabs)
    const bool is_top_tabs_layout =
        root && GTK_IS_WIDGET(root) &&
        (gtk_widget_has_css_class(GTK_WIDGET(root), "orion-normal-tabs-layout") ||
         gtk_widget_has_css_class(GTK_WIDGET(root), "orion-compact-layout"));
    const bool crisp_light_top_bar =
        is_top_tabs_layout && !bar_dark && !self->extend_content_to_top_edge;

    if (self->top_bar && gtk_widget_get_visible(self->top_bar) && bar_h > 0.5f) {
        if (crisp_light_top_bar) {
            clear_toolbar_blur_cache(self);
            const graphene_rect_t bar_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, bar_h);
            const GdkRGBA pure_white{1.0f, 1.0f, 1.0f, 0.985f};
            gtk_snapshot_append_color(snapshot, &pure_white, &bar_rect);

            const graphene_rect_t sep_rect = GRAPHENE_RECT_INIT(0.0f, std::max(0.0f, bar_h - 1.0f), w, 1.0f);
            const GdkRGBA sep_col{0.0f, 0.0f, 0.0f, 0.075f};
            gtk_snapshot_append_color(snapshot, &sep_col, &sep_rect);

            if (!high_contrast) {
                render_toolbar_glass_pills_recursive(
                    self->top_bar, widget, snapshot, nullptr, nullptr, nullptr, /*bar_dark=*/false, /*use_frosted_glass=*/false);
            }
        } else if (self->extend_content_to_top_edge) {
            // Very gentle progressive top-edge feather scrim over live scrolling webpage
            // (soft enough that solid extended sticky/fixed headers stay seamless underneath)
            const float scrim_h = bar_h + 6.0f;
            const graphene_rect_t scrim_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, scrim_h);
            const graphene_point_t grad_start = GRAPHENE_POINT_INIT(0.0f, 0.0f);
            const graphene_point_t grad_end = GRAPHENE_POINT_INIT(0.0f, scrim_h);
            const GskColorStop stops[3] = {
                {0.00f, {active_bar_bg.red, active_bar_bg.green, active_bar_bg.blue, 0.22f}},
                {0.58f, {active_bar_bg.red, active_bar_bg.green, active_bar_bg.blue, 0.06f}},
                {1.00f, {active_bar_bg.red, active_bar_bg.green, active_bar_bg.blue, 0.00f}},
            };
            gtk_snapshot_append_linear_gradient(snapshot, &scrim_rect, &grad_start, &grad_end, stops, 3);

            if (!high_contrast) {
                const bool want_frosted = !save_power && !fast_transition && backdrop_node != nullptr && w > 1.0f && h > 1.0f;
                GdkTexture* shared_blur_tex = nullptr;
                GskRenderNode* shared_blur_node = nullptr;
                graphene_rect_t blur_draw_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);

                if (want_frosted) {
                    const float strip_h = std::min(h, bar_h + 32.0f);
                    const gboolean dark_b = bar_dark ? TRUE : FALSE;
                    const int scale_factor = gtk_widget_get_scale_factor(widget);
                    const graphene_rect_t strip_region = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, strip_h);
                    const uint64_t fingerprint = has_overscroll
                        ? 0ULL
                        : compute_backdrop_fingerprint(backdrop_node, &strip_region);

                    const bool dims_match =
                        self->toolbar_blur_texture != nullptr &&
                        std::abs(self->toolbar_blur_w - w) < 0.5f &&
                        std::abs(self->toolbar_blur_h - strip_h) < 0.5f &&
                        self->toolbar_blur_dark == dark_b &&
                        self->toolbar_blur_scale_factor == scale_factor;

                    const bool cache_hit =
                        !has_overscroll &&
                        dims_match &&
                        fingerprint != 0ULL &&
                        fingerprint == self->bar_blur_fingerprint;

                    const gint64 now_us = g_get_monotonic_time();
                    const bool throttled =
                        !cache_hit &&
                        dims_match &&
                        self->last_bar_blur_render_us > 0 &&
                        (now_us - self->last_bar_blur_render_us) < kBarBlurMinRenderIntervalUs;

                    if (cache_hit) {
                        shared_blur_tex = self->toolbar_blur_texture;
                        cancel_bar_blur_settle_timer(self);
                    } else if (throttled) {
                        shared_blur_tex = self->toolbar_blur_texture;
                        if (self->bar_blur_settle_timer_id == 0) {
                            self->bar_blur_settle_timer_id = g_timeout_add(
                                kBarBlurSettleDelayMs, on_bar_blur_settle_timeout, self);
                        }
                    } else {
                        cancel_bar_blur_settle_timer(self);
                        const float sw = std::max(2.0f, std::ceil(w * kToolbarStripScale));
                        const float sh = std::max(2.0f, std::ceil(strip_h * kToolbarStripScale));
                        GskRenderNode* strip_node = build_toolbar_strip_blur_node(backdrop_node, sw, sh, bar_dark);

                        GtkNative* native = gtk_widget_get_native(widget);
                        GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
                        if (strip_node && renderer) {
                            const graphene_rect_t tex_bounds = GRAPHENE_RECT_INIT(0.0f, 0.0f, sw, sh);
                            GdkTexture* rendered = gsk_renderer_render_texture(renderer, strip_node, &tex_bounds);
                            if (rendered) {
                                g_clear_object(&self->toolbar_blur_texture);
                                self->toolbar_blur_texture = rendered;
                                self->bar_blur_fingerprint = has_overscroll ? 0ULL : fingerprint;
                                self->last_bar_blur_render_us = now_us;
                                self->toolbar_blur_w = w;
                                self->toolbar_blur_h = strip_h;
                                self->toolbar_blur_dark = dark_b;
                                self->toolbar_blur_scale_factor = scale_factor;
                                shared_blur_tex = self->toolbar_blur_texture;
                                gsk_render_node_unref(strip_node);
                                strip_node = nullptr;
                            }
                        }
                        if (strip_node) {
                            // Graceful fallback when renderer is unavailable: single shared 0.5x blur node
                            shared_blur_node = strip_node;
                        }
                    }

                    if (shared_blur_tex) {
                        blur_draw_rect = GRAPHENE_RECT_INIT(
                            0.0f,
                            0.0f,
                            static_cast<float>(gdk_texture_get_width(shared_blur_tex)) / kToolbarStripScale,
                            static_cast<float>(gdk_texture_get_height(shared_blur_tex)) / kToolbarStripScale);
                    }
                } else {
                    clear_toolbar_blur_cache(self);
                }

                render_toolbar_glass_pills_recursive(
                    self->top_bar, widget, snapshot, shared_blur_tex, shared_blur_node,
                    shared_blur_tex ? &blur_draw_rect : nullptr, bar_dark,
                    want_frosted && (shared_blur_tex != nullptr || shared_blur_node != nullptr));

                if (shared_blur_node) {
                    gsk_render_node_unref(shared_blur_node);
                }
            } else {
                clear_toolbar_blur_cache(self);
            }
        } else {
            clear_toolbar_blur_cache(self);
            const graphene_rect_t bar_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, bar_h);
            gtk_snapshot_append_color(snapshot, &active_bar_bg, &bar_rect);

            if (!high_contrast) {
                render_toolbar_glass_pills_recursive(
                    self->top_bar, widget, snapshot, nullptr, nullptr, nullptr, bar_dark, /*use_frosted_glass=*/false);
            }
        }
    } else {
        clear_toolbar_blur_cache(self);
    }

    if (backdrop_node) {
        gsk_render_node_unref(backdrop_node);
    }

    // 3. Snapshot floating titlebar control icons & URL entry text cleanly on top of their capsules
    if (self->top_bar && gtk_widget_get_visible(self->top_bar)) {
        gtk_widget_snapshot_child(widget, self->top_bar, snapshot);
    }

    if (is_pinching) {
        gtk_snapshot_restore(snapshot);
    }
}

static void
orion_liquid_glass_view_dispose(GObject* object)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(object);
    clear_toolbar_blur_cache(self);
    if (self->power_listener_id != 0) {
        cirrus::power::unsubscribe(self->power_listener_id);
        self->power_listener_id = 0;
    }
    if (self->bar_anim_tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->bar_anim_tick_id);
        self->bar_anim_tick_id = 0;
    }
    g_clear_pointer(&self->content, gtk_widget_unparent);
    g_clear_pointer(&self->top_bar, gtk_widget_unparent);
    G_OBJECT_CLASS(orion_liquid_glass_view_parent_class)->dispose(object);
}

static void
orion_liquid_glass_view_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(object);
    switch (prop_id) {
        case PROP_CONTENT:
            g_value_set_object(value, self->content);
            break;
        case PROP_TOP_BAR:
            g_value_set_object(value, self->top_bar);
            break;
        case PROP_EXTEND_CONTENT_TO_TOP_EDGE:
            g_value_set_boolean(value, self->extend_content_to_top_edge);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_liquid_glass_view_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(object);
    switch (prop_id) {
        case PROP_CONTENT:
            orion_liquid_glass_view_set_content(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        case PROP_TOP_BAR:
            orion_liquid_glass_view_set_top_bar(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        case PROP_EXTEND_CONTENT_TO_TOP_EDGE:
            orion_liquid_glass_view_set_extend_content_to_top_edge(self, g_value_get_boolean(value));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_liquid_glass_view_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_liquid_glass_view_parent_class)->map(widget);
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    if (self->top_bar) {
        const bool bar_dark = self->has_bar_bg
            ? rgba_is_dark(self->bar_bg_target)
            : is_dark_theme_active(widget);
        sync_top_bar_contrast_class(self, bar_dark);
    }
}

static void
orion_liquid_glass_view_unmap(GtkWidget* widget)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    clear_toolbar_blur_cache(self);
    GTK_WIDGET_CLASS(orion_liquid_glass_view_parent_class)->unmap(widget);
}

static void
orion_liquid_glass_view_class_init(OrionLiquidGlassViewClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = orion_liquid_glass_view_dispose;
    object_class->get_property = orion_liquid_glass_view_get_property;
    object_class->set_property = orion_liquid_glass_view_set_property;

    widget_class->measure = orion_liquid_glass_view_measure;
    widget_class->size_allocate = orion_liquid_glass_view_size_allocate;
    widget_class->map = orion_liquid_glass_view_map;
    widget_class->unmap = orion_liquid_glass_view_unmap;
    widget_class->snapshot = orion_liquid_glass_view_snapshot;

    properties[PROP_CONTENT] = g_param_spec_object(
        "content", nullptr, nullptr, GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    properties[PROP_TOP_BAR] = g_param_spec_object(
        "top-bar", nullptr, nullptr, GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    properties[PROP_EXTEND_CONTENT_TO_TOP_EDGE] = g_param_spec_boolean(
        "extend-content-to-top-edge", nullptr, nullptr, FALSE,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, N_PROPS, properties);

    signals[SIG_BAR_HEIGHT_CHANGED] = g_signal_new(
        "bar-height-changed",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        nullptr, nullptr, nullptr,
        G_TYPE_NONE, 1, G_TYPE_FLOAT);
}

static void
orion_liquid_glass_view_init(OrionLiquidGlassView* self)
{
    self->extend_content_to_top_edge = FALSE;
    self->overscroll_x = 0.0;
    self->overscroll_y = 0.0;
    self->pinch_scale = 1.0;
    self->overscroll_top_bg = GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f};
    self->overscroll_bottom_bg = GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f};
    self->overscroll_side_bg = GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f};
    self->has_overscroll_top_bg = FALSE;
    self->has_overscroll_bottom_bg = FALSE;
    self->has_overscroll_side_bg = FALSE;
    self->bar_bg = GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f};
    self->bar_bg_start = self->bar_bg;
    self->bar_bg_target = self->bar_bg;
    self->has_bar_bg = FALSE;
    self->bar_anim_start_us = 0;
    self->bar_anim_tick_id = 0;
    self->last_reported_bar_h = -1.0f;
    self->toolbar_blur_texture = nullptr;
    self->bar_blur_fingerprint = 0;
    self->last_bar_blur_render_us = 0;
    self->bar_blur_settle_timer_id = 0;
    self->toolbar_blur_w = 0.0f;
    self->toolbar_blur_h = 0.0f;
    self->toolbar_blur_dark = FALSE;
    self->toolbar_blur_scale_factor = 0;
    self->power_listener_id = cirrus::power::subscribe([self](const cirrus::power::PowerState&) {
        gtk_widget_queue_draw(GTK_WIDGET(self));
    });
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
}

OrionLiquidGlassView*
orion_liquid_glass_view_new(void)
{
    return ORION_LIQUID_GLASS_VIEW(g_object_new(ORION_TYPE_LIQUID_GLASS_VIEW, nullptr));
}

void
orion_liquid_glass_view_set_content(OrionLiquidGlassView* self, GtkWidget* content)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (self->content == content) return;

    clear_toolbar_blur_cache(self);
    g_clear_pointer(&self->content, gtk_widget_unparent);
    self->content = content;
    if (self->content) {
        if (self->top_bar) {
            gtk_widget_insert_before(self->content, GTK_WIDGET(self), self->top_bar);
        } else {
            gtk_widget_set_parent(self->content, GTK_WIDGET(self));
        }
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_CONTENT]);
}

GtkWidget*
orion_liquid_glass_view_get_content(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), nullptr);
    return self->content;
}

void
orion_liquid_glass_view_set_top_bar(OrionLiquidGlassView* self, GtkWidget* top_bar)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (self->top_bar == top_bar) return;

    g_clear_pointer(&self->top_bar, gtk_widget_unparent);
    self->top_bar = top_bar;
    if (self->top_bar) {
        gtk_widget_set_parent(self->top_bar, GTK_WIDGET(self));
        const bool bar_dark = self->has_bar_bg
            ? rgba_is_dark(self->bar_bg_target)
            : is_dark_theme_active(GTK_WIDGET(self));
        sync_top_bar_contrast_class(self, bar_dark);
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_TOP_BAR]);
}

GtkWidget*
orion_liquid_glass_view_get_top_bar(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), nullptr);
    return self->top_bar;
}

float
orion_liquid_glass_view_get_visible_top_bar_height(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), 0.0f);
    return self->extend_content_to_top_edge ? compute_visible_top_bar_height(self) : 0.0f;
}

void
orion_liquid_glass_view_set_extend_content_to_top_edge(OrionLiquidGlassView* self, gboolean extend)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    extend = !!extend;
    if (self->extend_content_to_top_edge == extend) return;
    self->extend_content_to_top_edge = extend;
    clear_toolbar_blur_cache(self);
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_EXTEND_CONTENT_TO_TOP_EDGE]);
}

gboolean
orion_liquid_glass_view_get_extend_content_to_top_edge(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), TRUE);
    return self->extend_content_to_top_edge;
}

void
orion_liquid_glass_view_set_overscroll_offset(OrionLiquidGlassView* self, double offset_x, double offset_y)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (std::abs(self->overscroll_x - offset_x) < 0.01 &&
        std::abs(self->overscroll_y - offset_y) < 0.01) {
        return;
    }
    self->overscroll_x = offset_x;
    self->overscroll_y = offset_y;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

double
orion_liquid_glass_view_get_overscroll_offset_y(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), 0.0);
    return self->overscroll_y;
}

void
orion_liquid_glass_view_set_pinch_scale(OrionLiquidGlassView* self, double scale)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    double clamped = std::clamp(scale, 0.55, 1.0);
    if (std::abs(self->pinch_scale - clamped) < 0.0005) {
        return;
    }
    self->pinch_scale = clamped;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

double
orion_liquid_glass_view_get_pinch_scale(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), 1.0);
    return self->pinch_scale;
}

void
orion_liquid_glass_view_set_overview_transition(OrionLiquidGlassView* self, gboolean active)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    active = !!active;
    if (self->overview_transition == active) {
        return;
    }
    self->overview_transition = active;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

void
orion_liquid_glass_view_set_overscroll_edge_backgrounds(
    OrionLiquidGlassView* self,
    const GdkRGBA* top_color,
    const GdkRGBA* bottom_color,
    const GdkRGBA* side_color)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    const bool top_changed = update_overscroll_edge_slot(
        self->overscroll_top_bg, self->has_overscroll_top_bg, top_color);
    const bool bottom_changed = update_overscroll_edge_slot(
        self->overscroll_bottom_bg, self->has_overscroll_bottom_bg, bottom_color);
    const bool side_changed = update_overscroll_edge_slot(
        self->overscroll_side_bg, self->has_overscroll_side_bg, side_color);

    if ((top_changed || bottom_changed || side_changed) &&
        (std::abs(self->overscroll_x) > 0.05 || std::abs(self->overscroll_y) > 0.05)) {
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

void
orion_liquid_glass_view_set_overscroll_background(OrionLiquidGlassView* self, const GdkRGBA* color)
{
    orion_liquid_glass_view_set_overscroll_edge_backgrounds(self, color, color, color);
}

void
orion_liquid_glass_view_set_bar_background(OrionLiquidGlassView* self, const GdkRGBA* color)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    GtkWidget* w = GTK_WIDGET(self);
    const GdkRGBA default_bg = effective_default_bar_bg(w);
    const bool had_custom = (self->has_bar_bg || self->bar_anim_tick_id != 0);
    const GdkRGBA current = had_custom ? self->bar_bg : default_bg;
    const GdkRGBA target = color ? GdkRGBA{color->red, color->green, color->blue, 1.0f} : default_bg;
    const bool next_has_bar_bg = (color != nullptr);

    sync_top_bar_contrast_class(self, next_has_bar_bg ? rgba_is_dark(target) : is_dark_theme_active(w));

    const bool same_target =
        (self->has_bar_bg == next_has_bar_bg) &&
        std::abs(self->bar_bg_target.red - target.red) < 0.004f &&
        std::abs(self->bar_bg_target.green - target.green) < 0.004f &&
        std::abs(self->bar_bg_target.blue - target.blue) < 0.004f;
    if (same_target) {
        return;
    }

    self->has_bar_bg = next_has_bar_bg;
    self->bar_bg_start = current;
    self->bar_bg_target = target;
    self->bar_anim_start_us = 0;

    if (!gtk_widget_get_mapped(w)) {
        self->bar_bg = target;
        if (self->bar_anim_tick_id != 0) {
            gtk_widget_remove_tick_callback(w, self->bar_anim_tick_id);
            self->bar_anim_tick_id = 0;
        }
        gtk_widget_queue_draw(w);
        return;
    }

    if (self->bar_anim_tick_id == 0) {
        self->bar_anim_tick_id = gtk_widget_add_tick_callback(w, on_bar_color_anim_tick, nullptr, nullptr);
    }
    gtk_widget_queue_draw(w);
}

GdkTexture*
orion_liquid_glass_render_card_backdrop(
    GskRenderer* renderer,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    gboolean dark)
{
    if (!renderer || !bg_node || viewport_w <= 1.0f || viewport_h <= 1.0f) {
        return nullptr;
    }

    constexpr float kCardBlurScale = 0.25f;
    const float sw = std::max(2.0f, std::ceil(viewport_w * kCardBlurScale));
    const float sh = std::max(2.0f, std::ceil(viewport_h * kCardBlurScale));
    const graphene_rect_t tex_bounds = GRAPHENE_RECT_INIT(0.0f, 0.0f, sw, sh);
    const float pad_scaled = 18.0f; // 72 logical px * 0.25
    const graphene_rect_t pad_scaled_rect = GRAPHENE_RECT_INIT(
        -pad_scaled, -pad_scaled, sw + pad_scaled * 2.0f, sh + pad_scaled * 2.0f);
    const GdkRGBA floor_bg = dark
        ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
        : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

    GtkSnapshot* snap = gtk_snapshot_new();
    gtk_snapshot_push_clip(snap, &tex_bounds);
    {
        const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.32f : 1.24f);
        const graphene_vec4_t zero_offset = *graphene_vec4_zero();
        gtk_snapshot_push_color_matrix(snap, &sat, &zero_offset);
        gtk_snapshot_push_blur(snap, 11.0);

        gtk_snapshot_append_color(snap, &floor_bg, &pad_scaled_rect);

        gtk_snapshot_save(snap);
        gtk_snapshot_scale(snap, kCardBlurScale, kCardBlurScale);
        const graphene_rect_t clip_logical = GRAPHENE_RECT_INIT(0.0f, 0.0f, viewport_w, viewport_h);
        gtk_snapshot_push_clip(snap, &clip_logical);
        gtk_snapshot_append_node(snap, bg_node);
        gtk_snapshot_pop(snap);
        gtk_snapshot_restore(snap);

        gtk_snapshot_pop(snap); // blur
        gtk_snapshot_pop(snap); // color matrix
    }
    gtk_snapshot_pop(snap); // clip

    GdkTexture* tex = nullptr;
    if (GskRenderNode* node = gtk_snapshot_free_to_node(snap)) {
        tex = gsk_renderer_render_texture(renderer, node, &tex_bounds);
        gsk_render_node_unref(node);
    }
    return tex;
}

void
orion_liquid_glass_append_card_with_backdrop(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    GdkTexture* cached_blur_tex,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    gboolean dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f || opacity <= 0.005f) {
        return;
    }

    const bool push_op = (opacity < 0.999f);
    if (push_op) {
        gtk_snapshot_push_opacity(snapshot, std::clamp(opacity, 0.0f, 1.0f));
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Soft floating ambient drop shadow
    {
        const GdkRGBA shadow_col = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.62f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.20f};
        gtk_snapshot_append_outset_shadow(
            snapshot,
            &rrect,
            &shadow_col,
            0.0f,
            dark ? 16.0f : 12.0f,
            0.0f,
            dark ? 44.0f : 32.0f);
    }

    // 2. Rounded Liquid Glass interior
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        if (cached_blur_tex) {
            // Zero-blur-pass reuse of pre-rendered 0.25x blurred window backdrop
            constexpr float kCardBlurScale = 0.25f;
            const graphene_rect_t full_rect = GRAPHENE_RECT_INIT(
                0.0f,
                0.0f,
                static_cast<float>(gdk_texture_get_width(cached_blur_tex)) / kCardBlurScale,
                static_cast<float>(gdk_texture_get_height(cached_blur_tex)) / kCardBlurScale);
            gtk_snapshot_append_texture(snapshot, cached_blur_tex, &full_rect);

            const GdkRGBA tint = dark
                ? GdkRGBA{0.07f, 0.07f, 0.085f, 0.86f}
                : GdkRGBA{0.98f, 0.98f, 0.99f, 0.90f};
            gtk_snapshot_append_color(snapshot, &tint, rect);
        } else if (!cirrus::power::should_save_power()) {
            // 2a. Real-time GPU frosted backdrop blur sampling bg_node at 0.25x scale
            //     (radius 11.0 in 0.25x space == radius 44.0 in 1x space, 16x fewer blur pixels)
            const float pad = 72.0f;
            const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(
                rect->origin.x - pad,
                rect->origin.y - pad,
                rect->size.width + pad * 2.0f,
                rect->size.height + pad * 2.0f);
            const GdkRGBA floor_bg = dark
                ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
                : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

            const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.32f : 1.24f);
            const graphene_vec4_t zero_offset = *graphene_vec4_zero();
            gtk_snapshot_save(snapshot);
            gtk_snapshot_scale(snapshot, 4.0f, 4.0f);
            gtk_snapshot_push_color_matrix(snapshot, &sat, &zero_offset);
            gtk_snapshot_push_blur(snapshot, 11.0);
            gtk_snapshot_scale(snapshot, 0.25f, 0.25f);

            // Solid floor guarantees zero transparent edge artifacts around the blur kernel
            gtk_snapshot_append_color(snapshot, &floor_bg, &pad_rect);
            if (bg_node && viewport_w > 1.0f && viewport_h > 1.0f) {
                gtk_snapshot_push_clip(snapshot, &pad_rect);
                gtk_snapshot_append_node(snapshot, bg_node);
                gtk_snapshot_pop(snapshot);
            }

            gtk_snapshot_pop(snapshot); // blur
            gtk_snapshot_pop(snapshot); // color matrix
            gtk_snapshot_restore(snapshot);

            // 2b. Clean matte smoked tint (zero glossy plastic top sheen or bottom bounce)
            const GdkRGBA tint = dark
                ? GdkRGBA{0.07f, 0.07f, 0.085f, 0.86f}
                : GdkRGBA{0.98f, 0.98f, 0.99f, 0.90f};
            gtk_snapshot_append_color(snapshot, &tint, rect);
        } else {
            // Power-saving fast path (battery / Power Saver / Low Power Mode):
            // crisp tinted matte glass with zero offscreen blur FBO passes.
            const GdkRGBA power_save_fill = dark
                ? GdkRGBA{0.085f, 0.087f, 0.102f, 0.95f}
                : GdkRGBA{0.978f, 0.980f, 0.988f, 0.96f};
            gtk_snapshot_append_color(snapshot, &power_save_fill, rect);
        }
    }
    gtk_snapshot_pop(snapshot);

    // 3. Subtle uniform 1px matte hairline rim
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.12f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.10f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }

    if (push_op) {
        gtk_snapshot_pop(snapshot);
    }
}

void
orion_liquid_glass_append_card(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    gboolean dark)
{
    orion_liquid_glass_append_card_with_backdrop(
        snapshot, bg_node, nullptr, viewport_w, viewport_h, rect, radius, opacity, dark);
}

// ============================================================================
// OrionWallpaperGlass — Real-Time Compositor Liquid Glass Sidebar powered by
// unified libglass (/dev/shm/libglass-<euid>, LIBGLASS_MATERIAL_SIDEBAR), with
// graceful static wallpaper fallback on non-Hyprland compositors
// ============================================================================

namespace {

LibGlassClient*
get_libglass_client()
{
    // Allow explicit opt-out via CIRRUS_NO_COMPOSITOR_GLASS=1 or unset HYPRLAND_INSTANCE_SIGNATURE.
    const char* no_glass = g_getenv("CIRRUS_NO_COMPOSITOR_GLASS");
    if (no_glass && (g_strcmp0(no_glass, "1") == 0 || g_ascii_strcasecmp(no_glass, "true") == 0)) {
        return nullptr;
    }
    const char* hypr_sig = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!hypr_sig || hypr_sig[0] == '\0') {
        return nullptr;
    }

    // Inside a Flatpak sandbox, --share=ipc exposes host /dev/shm/libglass-<euid>
    // while PID namespaces isolate getpid() from Hyprland's host pWindow->getPID().
    // Disable compositor SHM glass in Flatpak so the sidebar gracefully uses Cirrus's
    // built-in GPU Liquid Glass instead of turning transparent with an unmatched PID.
    static const bool s_in_flatpak = g_file_test("/.flatpak-info", G_FILE_TEST_EXISTS);
    if (s_in_flatpak) {
        return nullptr;
    }

    static LibGlassClient s_client{-1, nullptr};
    static bool s_attempted = false;
    if (!s_attempted) {
        s_attempted = true;
        libglass_open(&s_client);
    }
    return s_client.shm ? &s_client : nullptr;
}

uint32_t
next_sidebar_surface_id()
{
    static uint32_t s_next_id = 1u;
    return s_next_id++;
}

} // namespace

struct _OrionWallpaperGlass {
    GtkWidget parent_instance;

    GtkWidget* child;
    GdkTexture* wallpaper;
    GdkTexture* blurred_wallpaper_cache;
    gboolean blurred_cache_dark;
    int blurred_cache_w;
    int blurred_cache_h;
    gboolean last_synced_dark;
    float last_synced_win_w;
    float last_synced_win_h;
    float last_synced_vis_x;
    float last_synced_vis_y;
    float last_synced_vis_w;
    float last_synced_vis_h;
    GFileMonitor* state_monitor;
    GFileMonitor* config_monitor;
    guint reload_timeout_id;
    gint64 last_shm_check_us;
    uint32_t surface_id;
    int shm_slot;
    gboolean compositor_glass_active;

    OrionSidebarMaterial material;
    GWeakRef content_source_ref;
    GdkTexture* content_reflection_cache;
    int content_cache_w;
    int content_cache_h;
    gboolean content_cache_dark;
    guint content_refresh_id;
    gboolean content_reflection_dirty;
    gboolean snapshotting_content;
    int64_t last_content_capture_us;

    gboolean wallpaper_load_attempted;
    cirrus::power::ListenerId power_listener_id;
    GWeakRef watched_window_ref;
    gulong window_active_handler_id;
    GWeakRef watched_toplevel_ref;
    gulong toplevel_state_handler_id;
    gulong surface_width_handler_id;
    gulong surface_height_handler_id;
    guint resize_resync_idle_id;
};

enum {
    WG_PROP_0,
    WG_PROP_CHILD,
    WG_N_PROPS,
};

static GParamSpec* wg_properties[WG_N_PROPS] = {nullptr};

G_DEFINE_TYPE(OrionWallpaperGlass, orion_wallpaper_glass, GTK_TYPE_WIDGET)

namespace {

std::string
resolve_wallpaper_path()
{
    const char* home = g_get_home_dir();
    if (!home) return {};

    const std::string candidates[] = {
        std::string(home) + "/.local/state/omarchy/current/background",
        std::string(home) + "/.config/omarchy/current/background",
    };

    for (const auto& candidate : candidates) {
        if (g_file_test(candidate.c_str(), G_FILE_TEST_EXISTS)) {
            char* resolved = realpath(candidate.c_str(), nullptr);
            if (resolved) {
                std::string out(resolved);
                free(resolved);
                if (g_file_test(out.c_str(), G_FILE_TEST_IS_REGULAR)) {
                    return out;
                }
            }
            if (g_file_test(candidate.c_str(), G_FILE_TEST_IS_REGULAR)) {
                return candidate;
            }
        }
    }
    return {};
}

bool
needs_static_wallpaper(const OrionWallpaperGlass* self)
{
    return (self->material == ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS) && !self->compositor_glass_active;
}

void
release_wallpaper_textures(OrionWallpaperGlass* self)
{
    g_clear_object(&self->wallpaper);
    g_clear_object(&self->blurred_wallpaper_cache);
    self->wallpaper_load_attempted = FALSE;
}

GdkTexture*
texture_from_pixbuf(GdkPixbuf* pb)
{
    if (!pb) return nullptr;
    const int w = gdk_pixbuf_get_width(pb);
    const int h = gdk_pixbuf_get_height(pb);
    const int n_ch = gdk_pixbuf_get_n_channels(pb);
    const int bps = gdk_pixbuf_get_bits_per_sample(pb);
    const int src_stride = gdk_pixbuf_get_rowstride(pb);
    if (w <= 0 || h <= 0 || bps != 8 || (n_ch != 3 && n_ch != 4) || src_stride < w * n_ch) {
        return nullptr;
    }
    const guchar* src = gdk_pixbuf_read_pixels(pb);
    if (!src) return nullptr;

    const gsize row_bytes = static_cast<gsize>(w) * static_cast<gsize>(n_ch);
    const gsize total_bytes = row_bytes * static_cast<gsize>(h);
    auto* dst = static_cast<guchar*>(g_malloc(total_bytes));
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            dst + static_cast<gsize>(y) * row_bytes,
            src + static_cast<gsize>(y) * static_cast<gsize>(src_stride),
            row_bytes);
    }
    GBytes* bytes = g_bytes_new_take(dst, total_bytes);
    const GdkMemoryFormat fmt = (n_ch == 4) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    GdkTexture* tex = gdk_memory_texture_new(w, h, fmt, bytes, row_bytes);
    g_bytes_unref(bytes);
    return tex;
}

void
reload_wallpaper_texture(OrionWallpaperGlass* self, bool queue_redraw = true)
{
    if (!needs_static_wallpaper(self)) {
        release_wallpaper_textures(self);
        return;
    }

    self->wallpaper_load_attempted = TRUE;
    std::string path = resolve_wallpaper_path();
    if (path.empty()) {
        g_clear_object(&self->wallpaper);
        g_clear_object(&self->blurred_wallpaper_cache);
        if (queue_redraw) {
            gtk_widget_queue_draw(GTK_WIDGET(self));
        }
        return;
    }

    // Decode & downscale in-process via native libwebp / libjpeg / cairo PNG to <= 512px
    // (sidebar wallpaper is heavily blurred at 0.25x anyway), completely bypassing
    // glycin-image-rs / bwrap subprocess spawns (~57 MB PSS) and 4K/5K memfds.
    GError* err = nullptr;
    GdkTexture* tex = orion::gtk::load_scaled_texture_in_process(path.c_str(), 512, 512);
    if (!tex) {
        int orig_w = 0;
        int orig_h = 0;
        GdkPixbuf* pb = nullptr;
        if (gdk_pixbuf_get_file_info(path.c_str(), &orig_w, &orig_h) != nullptr &&
            orig_w > 0 && orig_h > 0 && orig_w <= 512 && orig_h <= 512) {
            pb = gdk_pixbuf_new_from_file(path.c_str(), &err);
        } else {
            pb = gdk_pixbuf_new_from_file_at_scale(path.c_str(), 512, 512, TRUE, &err);
        }

        if (pb) {
            GdkPixbuf* oriented = gdk_pixbuf_apply_embedded_orientation(pb);
            g_object_unref(pb);
            if (oriented) {
                tex = texture_from_pixbuf(oriented);
                g_object_unref(oriented);
            }
        } else {
            g_clear_error(&err);
            // Fallback for exotic formats not handled above (e.g. AVIF / HEIF / JXL).
            tex = gdk_texture_new_from_filename(path.c_str(), &err);
        }
    }

    if (err) {
        g_clear_error(&err);
    }
    if (!tex) {
        return;
    }

    g_clear_object(&self->wallpaper);
    g_clear_object(&self->blurred_wallpaper_cache);
    self->wallpaper = tex;
    if (queue_redraw) {
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

gboolean
on_wallpaper_reload_debounced(gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    self->reload_timeout_id = 0;
    self->wallpaper_load_attempted = FALSE;
    if (needs_static_wallpaper(self) && gtk_widget_get_mapped(GTK_WIDGET(self))) {
        reload_wallpaper_texture(self, true);
    } else {
        release_wallpaper_textures(self);
    }
    return G_SOURCE_REMOVE;
}

void
on_wallpaper_dir_changed(
    GFileMonitor* /*monitor*/,
    GFile* file,
    GFile* /*other_file*/,
    GFileMonitorEvent event_type,
    gpointer user_data)
{
    if (event_type != G_FILE_MONITOR_EVENT_CHANGED &&
        event_type != G_FILE_MONITOR_EVENT_CREATED &&
        event_type != G_FILE_MONITOR_EVENT_MOVED_IN &&
        event_type != G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED) {
        return;
    }
    if (file) {
        char* base = g_file_get_basename(file);
        bool relevant = (base && g_strcmp0(base, "background") == 0);
        g_free(base);
        if (!relevant) return;
    }

    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    if (self->reload_timeout_id) {
        g_source_remove(self->reload_timeout_id);
    }
    self->reload_timeout_id = g_timeout_add(120, on_wallpaper_reload_debounced, self);
}

void
setup_wallpaper_monitors(OrionWallpaperGlass* self)
{
    const char* home = g_get_home_dir();
    if (!home) return;

    auto watch_dir = [&](const std::string& dir_path) -> GFileMonitor* {
        if (!g_file_test(dir_path.c_str(), G_FILE_TEST_IS_DIR)) return nullptr;
        GFile* dir = g_file_new_for_path(dir_path.c_str());
        GFileMonitor* mon = g_file_monitor_directory(dir, G_FILE_MONITOR_NONE, nullptr, nullptr);
        g_object_unref(dir);
        if (mon) {
            g_signal_connect(mon, "changed", G_CALLBACK(on_wallpaper_dir_changed), self);
        }
        return mon;
    };

    self->state_monitor = watch_dir(std::string(home) + "/.local/state/omarchy/current");
    self->config_monitor = watch_dir(std::string(home) + "/.config/omarchy/current");
}

void
sync_compositor_glass_state(OrionWallpaperGlass* self, bool force_hidden = false)
{
    GtkWidget* widget = GTK_WIDGET(self);
    const bool wants_desktop_glass = (self->material == ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS);
    LibGlassClient* client = get_libglass_client();
    const bool plugin_alive = libglass_plugin_alive(client);

    // Ensure our SHM slot is allocated and still owned by (self_pid, self->surface_id)
    if (client && client->shm) {
        const int32_t self_pid = static_cast<int32_t>(getpid());
        if (self->shm_slot >= 0 && static_cast<uint32_t>(self->shm_slot) < LIBGLASS_MAX_REGIONS) {
            const LibGlassRegion* cur = &client->shm->regions[self->shm_slot];
            if (__atomic_load_n(&cur->pid, __ATOMIC_ACQUIRE) != self_pid ||
                __atomic_load_n(&cur->surface_id, __ATOMIC_ACQUIRE) != self->surface_id) {
                self->shm_slot = -1;
            }
        }
        if (self->shm_slot < 0) {
            self->shm_slot = libglass_alloc_slot(client, self->surface_id);
        }
    }

    // Only mark the sidebar transparent (.orion-compositor-glass) when the compositor plugin
    // is alive AND we hold a valid SHM slot so the sidebar can never turn bare-transparent.
    const bool alive = wants_desktop_glass && plugin_alive && (self->shm_slot >= 0);

    GtkRoot* root = gtk_widget_get_root(widget);
    if (root) {
        GtkWidget* root_widget = GTK_WIDGET(root);
        if (alive) {
            if (!gtk_widget_has_css_class(root_widget, "orion-compositor-glass")) {
                gtk_widget_add_css_class(root_widget, "orion-compositor-glass");
            }
        } else {
            if (gtk_widget_has_css_class(root_widget, "orion-compositor-glass")) {
                gtk_widget_remove_css_class(root_widget, "orion-compositor-glass");
            }
        }
    }

    if (self->compositor_glass_active != (alive ? TRUE : FALSE)) {
        self->compositor_glass_active = alive ? TRUE : FALSE;
        gtk_widget_queue_draw(widget);
    }
    if (alive || !wants_desktop_glass) {
        release_wallpaper_textures(self);
    }

    if (!client || self->shm_slot < 0) {
        return;
    }

    const bool dark = is_dark_theme_active(widget);
    self->last_synced_dark = dark ? TRUE : FALSE;
    LibGlassRegion reg = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, !dark);
    if (!dark) {
        // Crisp luminous white Light Mode sidebar frost: stays genuinely white even over
        // dark desktop wallpapers while preserving a whisper of ambient desktop warmth.
        reg.tint[0] = 1.000f;
        reg.tint[1] = 1.000f;
        reg.tint[2] = 1.000f;
        reg.tint[3] = 0.94f;
        reg.adaptive_max = 0.0f;
        reg.saturation = 1.24f;
    }
    reg.surface_id = self->surface_id;
    // Always keep LIBGLASS_FLAG_POPUP_GLASS active on this PID so context menus,
    // keychain autofill popovers, omnibox & toolbar popovers render with 240 Hz
    // native compositor Liquid Glass even when the sidebar uses Solid or Content Glass.
    reg.flags |= LIBGLASS_FLAG_POPUP_GLASS;
    const uint32_t popup_only_flags = LIBGLASS_FLAG_POPUP_GLASS | (!dark ? LIBGLASS_FLAG_LIGHT : 0u);

    if (!wants_desktop_glass || force_hidden || !root || !gtk_widget_get_mapped(widget) || !gtk_widget_get_visible(widget)) {
        reg.flags = popup_only_flags;
        reg.opacity = 0.0f;
        reg.w = 0.0f;
        reg.h = 0.0f;
        self->last_synced_win_w = 0.0f;
        self->last_synced_win_h = 0.0f;
        self->last_synced_vis_w = 0.0f;
        self->last_synced_vis_h = 0.0f;
        libglass_update_slot(client, self->shm_slot, &reg);
        return;
    }

    GtkWidget* root_widget = GTK_WIDGET(root);
    const float win_w = static_cast<float>(gtk_widget_get_width(root_widget));
    const float win_h = static_cast<float>(gtk_widget_get_height(root_widget));

    graphene_rect_t bounds{};
    if (!gtk_widget_compute_bounds(widget, root_widget, &bounds) || win_w <= 0.0f || win_h <= 0.0f) {
        reg.flags = popup_only_flags;
        reg.opacity = 0.0f;
        reg.w = 0.0f;
        reg.h = 0.0f;
        self->last_synced_win_w = 0.0f;
        self->last_synced_win_h = 0.0f;
        self->last_synced_vis_w = 0.0f;
        self->last_synced_vis_h = 0.0f;
        libglass_update_slot(client, self->shm_slot, &reg);
        return;
    }

    // Clip to visible window rect so AdwOverlaySplitView slide-in/out animations
    // seamlessly update the live compositor glass width frame-by-frame.
    const float vis_x = std::max(0.0f, bounds.origin.x);
    const float vis_y = std::max(0.0f, bounds.origin.y);
    const float vis_r = std::min(win_w, bounds.origin.x + bounds.size.width);
    const float vis_b = std::min(win_h, bounds.origin.y + bounds.size.height);
    const float vis_w = std::max(0.0f, vis_r - vis_x);
    const float vis_h = std::max(0.0f, vis_b - vis_y);

    reg.win_w = win_w;
    reg.win_h = win_h;
    reg.x     = vis_x;
    reg.y     = vis_y;
    reg.w     = vis_w;
    reg.h     = vis_h;
    if (vis_w <= 1.0f || vis_h <= 1.0f) {
        reg.flags = popup_only_flags;
        reg.opacity = 0.0f;
    }

    self->last_synced_win_w = win_w;
    self->last_synced_win_h = win_h;
    self->last_synced_vis_x = vis_x;
    self->last_synced_vis_y = vis_y;
    self->last_synced_vis_w = vis_w;
    self->last_synced_vis_h = vis_h;
    libglass_update_slot(client, self->shm_slot, &reg);
}

bool
is_wallpaper_glass_window_active_and_visible(OrionWallpaperGlass* self)
{
    GtkWidget* widget = GTK_WIDGET(self);
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!root || !GTK_IS_WINDOW(root)) {
        return false;
    }
    if (!gtk_window_is_active(GTK_WINDOW(root))) {
        return false;
    }
    GtkNative* native = gtk_widget_get_native(widget);
    GdkSurface* surface = native ? gtk_native_get_surface(native) : nullptr;
    if (surface && GDK_IS_TOPLEVEL(surface)) {
        const GdkToplevelState state = gdk_toplevel_get_state(GDK_TOPLEVEL(surface));
        if (state & (GDK_TOPLEVEL_STATE_SUSPENDED | GDK_TOPLEVEL_STATE_MINIMIZED)) {
            return false;
        }
    }
    return true;
}

constexpr gint64 kShmRefreshMinIntervalUs = 30LL * G_USEC_PER_SEC;

void
maybe_refresh_compositor_glass_shm(OrionWallpaperGlass* self, bool force)
{
    if (!gtk_widget_get_mapped(GTK_WIDGET(self))) {
        return;
    }
    const gint64 now_us = g_get_monotonic_time();
    if (!force &&
        self->last_shm_check_us > 0 &&
        (now_us - self->last_shm_check_us) < kShmRefreshMinIntervalUs) {
        return;
    }
    self->last_shm_check_us = now_us;
    sync_compositor_glass_state(self, false);
}

gboolean
on_content_reflection_oneshot(gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    self->content_refresh_id = 0;
    if (self->material != ORION_SIDEBAR_MATERIAL_CONTENT_GLASS ||
        cirrus::power::should_save_power() ||
        !is_wallpaper_glass_window_active_and_visible(self)) {
        return G_SOURCE_REMOVE;
    }
    GtkWidget* w = GTK_WIDGET(self);
    if (gtk_widget_get_mapped(w) && gtk_widget_get_visible(w) && gtk_widget_get_width(w) > 4) {
        self->content_reflection_dirty = TRUE;
        gtk_widget_queue_draw(w);
    }
    return G_SOURCE_REMOVE;
}

void
schedule_content_reflection_oneshot(OrionWallpaperGlass* self)
{
    if (self->material != ORION_SIDEBAR_MATERIAL_CONTENT_GLASS ||
        cirrus::power::should_save_power() ||
        !gtk_widget_get_mapped(GTK_WIDGET(self)) ||
        !is_wallpaper_glass_window_active_and_visible(self)) {
        return;
    }
    if (self->content_refresh_id != 0) {
        return; // Coalesce rapid invalidations into the already-scheduled one-shot
    }
    const int64_t now_us = g_get_monotonic_time();
    const int64_t elapsed_ms = (self->last_content_capture_us > 0 && now_us >= self->last_content_capture_us)
        ? (now_us - self->last_content_capture_us) / 1000
        : 500;
    const guint delay_ms = (elapsed_ms >= 500)
        ? 50u
        : static_cast<guint>(std::clamp<int64_t>(500 - elapsed_ms, 50, 500));
    self->content_refresh_id = g_timeout_add(delay_ms, on_content_reflection_oneshot, self);
}

void
sync_content_refresh_timer(OrionWallpaperGlass* self)
{
    const bool active = (self->material == ORION_SIDEBAR_MATERIAL_CONTENT_GLASS) &&
                        gtk_widget_get_mapped(GTK_WIDGET(self)) &&
                        !cirrus::power::should_save_power() &&
                        is_wallpaper_glass_window_active_and_visible(self);
    if (!active) {
        if (self->content_refresh_id != 0) {
            g_source_remove(self->content_refresh_id);
            self->content_refresh_id = 0;
        }
        return;
    }
    if (self->content_reflection_dirty || !self->content_reflection_cache) {
        schedule_content_reflection_oneshot(self);
    }
}

gboolean
on_wallpaper_glass_resize_resync_idle(gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    self->resize_resync_idle_id = 0;
    GtkWidget* widget = GTK_WIDGET(self);
    if (!gtk_widget_get_mapped(widget)) {
        return G_SOURCE_REMOVE;
    }
    self->last_shm_check_us = g_get_monotonic_time();
    sync_compositor_glass_state(self, false);
    if (self->material == ORION_SIDEBAR_MATERIAL_CONTENT_GLASS) {
        self->content_reflection_dirty = TRUE;
    }
    gtk_widget_queue_draw(widget);
    return G_SOURCE_REMOVE;
}

void
on_wallpaper_glass_surface_resized(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    GtkWidget* widget = GTK_WIDGET(self);
    if (!gtk_widget_get_mapped(widget)) {
        return;
    }
    self->last_shm_check_us = g_get_monotonic_time();
    sync_compositor_glass_state(self, false);
    if (self->resize_resync_idle_id == 0) {
        self->resize_resync_idle_id = g_idle_add(on_wallpaper_glass_resize_resync_idle, self);
    }
}

void
on_wallpaper_glass_window_state_changed(GObject* /*obj*/, GParamSpec* /*pspec*/, gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    GtkWidget* widget = GTK_WIDGET(self);
    if (gtk_widget_get_mapped(widget)) {
        bool force_refresh = false;
        if (GtkRoot* root = gtk_widget_get_root(widget)) {
            GtkWidget* root_widget = GTK_WIDGET(root);
            const float win_w = static_cast<float>(gtk_widget_get_width(root_widget));
            const float win_h = static_cast<float>(gtk_widget_get_height(root_widget));
            if (std::abs(win_w - self->last_synced_win_w) > 0.5f ||
                std::abs(win_h - self->last_synced_win_h) > 0.5f) {
                force_refresh = true;
            }
        }
        maybe_refresh_compositor_glass_shm(self, force_refresh);
    }
    sync_content_refresh_timer(self);
}

void
disconnect_window_watchers(OrionWallpaperGlass* self)
{
    if (auto* win = static_cast<GtkWindow*>(g_weak_ref_get(&self->watched_window_ref))) {
        if (self->window_active_handler_id != 0) {
            g_signal_handler_disconnect(win, self->window_active_handler_id);
        }
        g_object_unref(win);
    }
    self->window_active_handler_id = 0;
    g_weak_ref_set(&self->watched_window_ref, nullptr);

    if (auto* surface = static_cast<GdkSurface*>(g_weak_ref_get(&self->watched_toplevel_ref))) {
        if (self->toplevel_state_handler_id != 0) {
            g_signal_handler_disconnect(surface, self->toplevel_state_handler_id);
        }
        if (self->surface_width_handler_id != 0) {
            g_signal_handler_disconnect(surface, self->surface_width_handler_id);
        }
        if (self->surface_height_handler_id != 0) {
            g_signal_handler_disconnect(surface, self->surface_height_handler_id);
        }
        g_object_unref(surface);
    }
    self->toplevel_state_handler_id = 0;
    self->surface_width_handler_id = 0;
    self->surface_height_handler_id = 0;
    g_weak_ref_set(&self->watched_toplevel_ref, nullptr);

    if (self->resize_resync_idle_id != 0) {
        g_source_remove(self->resize_resync_idle_id);
        self->resize_resync_idle_id = 0;
    }
}

void
connect_window_watchers(OrionWallpaperGlass* self)
{
    disconnect_window_watchers(self);
    GtkWidget* widget = GTK_WIDGET(self);
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && GTK_IS_WINDOW(root)) {
        g_weak_ref_set(&self->watched_window_ref, root);
        self->window_active_handler_id = g_signal_connect(
            root, "notify::is-active", G_CALLBACK(on_wallpaper_glass_window_state_changed), self);
    }
    GtkNative* native = gtk_widget_get_native(widget);
    GdkSurface* surface = native ? gtk_native_get_surface(native) : nullptr;
    if (surface) {
        g_weak_ref_set(&self->watched_toplevel_ref, surface);
        if (GDK_IS_TOPLEVEL(surface)) {
            self->toplevel_state_handler_id = g_signal_connect(
                surface, "notify::state", G_CALLBACK(on_wallpaper_glass_window_state_changed), self);
        }
        self->surface_width_handler_id = g_signal_connect(
            surface, "notify::width", G_CALLBACK(on_wallpaper_glass_surface_resized), self);
        self->surface_height_handler_id = g_signal_connect(
            surface, "notify::height", G_CALLBACK(on_wallpaper_glass_surface_resized), self);
    }
}

void
refresh_content_reflection_texture(OrionWallpaperGlass* self, float w, float h, bool dark)
{
    if (self->snapshotting_content || cirrus::power::should_save_power()) return;
    GtkWidget* src = GTK_WIDGET(g_weak_ref_get(&self->content_source_ref));
    if (!src) return;

    const int64_t now_us = g_get_monotonic_time();
    const int iw = std::max(1, static_cast<int>(std::lround(w)));
    const int ih = std::max(1, static_cast<int>(std::lround(h)));
    const gboolean dark_b = dark ? TRUE : FALSE;
    const bool size_changed = !self->content_reflection_cache ||
                              self->content_cache_dark != dark_b ||
                              std::abs(self->content_cache_w - iw) > 4 ||
                              std::abs(self->content_cache_h - ih) > 4;

    if (!size_changed && !self->content_reflection_dirty) {
        g_object_unref(src);
        return;
    }
    if (!size_changed && self->last_content_capture_us > 0 && (now_us - self->last_content_capture_us) < 450000) {
        g_object_unref(src);
        return;
    }

    GtkNative* native = gtk_widget_get_native(GTK_WIDGET(self));
    GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
    const int src_w = gtk_widget_get_width(src);
    const int src_h = gtk_widget_get_height(src);
    if (!renderer || !gtk_widget_get_mapped(src) || src_w <= 8 || src_h <= 8) {
        g_object_unref(src);
        return;
    }

    self->snapshotting_content = TRUE;
    GtkSnapshot* src_snap = gtk_snapshot_new();
    GtkWidgetClass* src_cls = GTK_WIDGET_GET_CLASS(src);
    if (src_cls && src_cls->snapshot) {
        src_cls->snapshot(src, src_snap);
    }
    GskRenderNode* src_node = gtk_snapshot_free_to_node(src_snap);
    self->snapshotting_content = FALSE;
    g_object_unref(src);

    if (!src_node) return;

    constexpr float kDownscale = 0.25f;
    const float cw = std::max(8.0f, std::round(w * kDownscale));
    const float ch = std::max(8.0f, std::round(h * kDownscale));
    const graphene_rect_t cache_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, cw, ch);

    const GdkRGBA base_bg = dark
        ? GdkRGBA{0.05f, 0.05f, 0.07f, 1.0f}
        : GdkRGBA{0.94f, 0.94f, 0.97f, 1.0f};

    GtkSnapshot* blur_snap = gtk_snapshot_new();
    gtk_snapshot_push_clip(blur_snap, &cache_rect);
    {
        const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.42f : 1.28f);
        const graphene_vec4_t zero_offset = *graphene_vec4_zero();
        gtk_snapshot_push_color_matrix(blur_snap, &sat, &zero_offset);
        gtk_snapshot_push_blur(blur_snap, 42.0 * kDownscale);

        const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(-20.0f, -20.0f, cw + 40.0f, ch + 40.0f);
        gtk_snapshot_append_color(blur_snap, &base_bg, &pad_rect);

        // Horizontally mirror the left edge of the right-hand content pane so the sidebar
        // optically reflects the adjacent webpage across the glass divider.
        const float sample_w = std::min(static_cast<float>(src_w), std::max(w * 1.35f, 280.0f));
        const float sx = cw / std::max(1.0f, sample_w);
        const float sy = ch / std::max(1.0f, static_cast<float>(src_h));

        gtk_snapshot_save(blur_snap);
        const graphene_point_t mirror_origin = GRAPHENE_POINT_INIT(cw, 0.0f);
        gtk_snapshot_translate(blur_snap, &mirror_origin);
        gtk_snapshot_scale(blur_snap, -sx, sy);
        gtk_snapshot_append_node(blur_snap, src_node);
        gtk_snapshot_restore(blur_snap);

        gtk_snapshot_pop(blur_snap); // blur
        gtk_snapshot_pop(blur_snap); // saturation
    }
    gtk_snapshot_pop(blur_snap); // clip

    gsk_render_node_unref(src_node);

    if (GskRenderNode* out_node = gtk_snapshot_free_to_node(blur_snap)) {
        g_clear_object(&self->content_reflection_cache);
        self->content_reflection_cache = gsk_renderer_render_texture(renderer, out_node, &cache_rect);
        self->content_cache_w = iw;
        self->content_cache_h = ih;
        self->content_cache_dark = dark_b;
        self->last_content_capture_us = now_us;
        self->content_reflection_dirty = FALSE;
        gsk_render_node_unref(out_node);
    }
}

} // namespace

static void
orion_wallpaper_glass_measure(
    GtkWidget* widget,
    GtkOrientation orientation,
    int for_size,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    if (self->child && gtk_widget_should_layout(self->child)) {
        gtk_widget_measure(self->child, orientation, for_size, minimum, natural, minimum_baseline, natural_baseline);
    } else {
        *minimum = 0;
        *natural = 0;
        if (minimum_baseline) *minimum_baseline = -1;
        if (natural_baseline) *natural_baseline = -1;
    }
}

static void
orion_wallpaper_glass_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    if (self->child && gtk_widget_should_layout(self->child)) {
        GtkAllocation alloc = {0, 0, width, height};
        gtk_widget_size_allocate(self->child, &alloc, baseline);
    }
    const float prev_win_w = self->last_synced_win_w;
    const float prev_win_h = self->last_synced_win_h;
    const float prev_vis_x = self->last_synced_vis_x;
    const float prev_vis_y = self->last_synced_vis_y;
    const float prev_vis_w = self->last_synced_vis_w;
    const float prev_vis_h = self->last_synced_vis_h;
    sync_compositor_glass_state(self, false);
    if (self->compositor_glass_active &&
        (std::abs(self->last_synced_win_w - prev_win_w) > 0.5f ||
         std::abs(self->last_synced_win_h - prev_win_h) > 0.5f ||
         std::abs(self->last_synced_vis_x - prev_vis_x) > 0.5f ||
         std::abs(self->last_synced_vis_y - prev_vis_y) > 0.5f ||
         std::abs(self->last_synced_vis_w - prev_vis_w) > 0.5f ||
         std::abs(self->last_synced_vis_h - prev_vis_h) > 0.5f)) {
        gtk_widget_queue_draw(widget);
    }
}

static void
orion_wallpaper_glass_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_wallpaper_glass_parent_class)->map(widget);
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    connect_window_watchers(self);
    maybe_refresh_compositor_glass_shm(self, true);
    sync_content_refresh_timer(self);
}

static void
orion_wallpaper_glass_unmap(GtkWidget* widget)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    disconnect_window_watchers(self);
    if (self->content_refresh_id != 0) {
        g_source_remove(self->content_refresh_id);
        self->content_refresh_id = 0;
    }
    sync_compositor_glass_state(self, true);
    GTK_WIDGET_CLASS(orion_wallpaper_glass_parent_class)->unmap(widget);
}

static void
orion_wallpaper_glass_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) return;

    const bool dark = is_dark_theme_active(widget);
    bool needs_shm_resync = (self->last_synced_dark != (dark ? TRUE : FALSE));
    if (!needs_shm_resync && self->material == ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS) {
        if (self->shm_slot < 0) {
            needs_shm_resync = true;
        } else if (GtkRoot* root = gtk_widget_get_root(widget)) {
            GtkWidget* root_widget = GTK_WIDGET(root);
            const float win_w = static_cast<float>(gtk_widget_get_width(root_widget));
            const float win_h = static_cast<float>(gtk_widget_get_height(root_widget));
            graphene_rect_t bounds{};
            if (win_w > 0.0f && win_h > 0.0f &&
                gtk_widget_compute_bounds(widget, root_widget, &bounds)) {
                const float vis_x = std::max(0.0f, bounds.origin.x);
                const float vis_y = std::max(0.0f, bounds.origin.y);
                const float vis_w = std::max(0.0f, std::min(win_w, bounds.origin.x + bounds.size.width) - vis_x);
                const float vis_h = std::max(0.0f, std::min(win_h, bounds.origin.y + bounds.size.height) - vis_y);
                if (std::abs(win_w - self->last_synced_win_w) > 0.5f ||
                    std::abs(win_h - self->last_synced_win_h) > 0.5f ||
                    std::abs(vis_x - self->last_synced_vis_x) > 0.5f ||
                    std::abs(vis_y - self->last_synced_vis_y) > 0.5f ||
                    std::abs(vis_w - self->last_synced_vis_w) > 0.5f ||
                    std::abs(vis_h - self->last_synced_vis_h) > 0.5f) {
                    needs_shm_resync = true;
                }
            }
        }
    }
    if (needs_shm_resync) {
        sync_compositor_glass_state(self, false);
    }

    // Real-time 240 Hz compositor-native Liquid Glass path (liborion_glass.so):
    // leave the sidebar background completely transparent (alpha = 0) so Hyprland's
    // live GPU optical frost & refraction renders behind it in real time.
    if (self->compositor_glass_active) {
        if (self->child && gtk_widget_get_visible(self->child)) {
            gtk_widget_snapshot_child(widget, self->child, snapshot);
        }
        return;
    }

    const graphene_rect_t rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);

    // Mode 1: Crisp adaptive Solid Color sidebar
    // Light mode uses clean pure white (#ffffff) paired with soft gray selected tabs.
    if (self->material == ORION_SIDEBAR_MATERIAL_SOLID) {
        const GdkRGBA solid_bg = dark
            ? GdkRGBA{0.075f, 0.075f, 0.090f, 1.0f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 1.0f};
        gtk_snapshot_append_color(snapshot, &solid_bg, &rect);

        if (self->child && gtk_widget_get_visible(self->child)) {
            gtk_widget_snapshot_child(widget, self->child, snapshot);
        }
        return;
    }

    // Mode 2: Content Glass — GPU frosted refraction reflecting the webpage on the right
    if (self->material == ORION_SIDEBAR_MATERIAL_CONTENT_GLASS) {
        const GdkRGBA base_bg = dark
            ? GdkRGBA{0.05f, 0.05f, 0.07f, 1.0f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 1.0f};
        gtk_snapshot_append_color(snapshot, &base_bg, &rect);

        refresh_content_reflection_texture(self, w, h, dark);
        if (self->content_reflection_cache) {
            gtk_snapshot_append_texture(snapshot, self->content_reflection_cache, &rect);
        }

        // Translucent frosted glass scrim + specular rim over the content reflection
        const graphene_point_t p0 = GRAPHENE_POINT_INIT(0.0f, 0.0f);
        const graphene_point_t p1 = GRAPHENE_POINT_INIT(w, 0.0f);
        const GskColorStop dark_stops[3] = {
            {0.0f,  GdkRGBA{0.04f, 0.04f, 0.06f, 0.52f}},
            {0.65f, GdkRGBA{0.04f, 0.04f, 0.06f, 0.40f}},
            {1.0f,  GdkRGBA{0.06f, 0.06f, 0.08f, 0.32f}},
        };
        const GskColorStop light_stops[3] = {
            {0.0f,  GdkRGBA{1.0f, 1.0f, 1.0f, 0.93f}},
            {0.65f, GdkRGBA{1.0f, 1.0f, 1.0f, 0.90f}},
            {1.0f,  GdkRGBA{1.0f, 1.0f, 1.0f, 0.87f}},
        };
        gtk_snapshot_append_linear_gradient(
            snapshot, &rect, &p0, &p1, dark ? dark_stops : light_stops, 3);

        const graphene_rect_t right_rim = GRAPHENE_RECT_INIT(w - 1.0f, 0.0f, 1.0f, h);
        const GdkRGBA right_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.11f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.78f};
        gtk_snapshot_append_color(snapshot, &right_col, &right_rim);

        if (self->child && gtk_widget_get_visible(self->child)) {
            gtk_widget_snapshot_child(widget, self->child, snapshot);
        }
        return;
    }

    // Mode 3 (Desktop Glass fallback when compositor plugin isn't active):
    // 1. Load desktop wallpaper once if available (non-libglass compositors)
    if (!self->wallpaper && !self->wallpaper_load_attempted) {
        reload_wallpaper_texture(self, false);
    }

    const GdkRGBA base_bg = dark
        ? GdkRGBA{20.0f / 255.0f, 21.0f / 255.0f, 25.0f / 255.0f, 0.96f}
        : GdkRGBA{1.0f, 1.0f, 1.0f, 1.0f};

    // 2. Desktop wallpaper mapped at 1:1 monitor aspect-fill scale through cached GPU Liquid Glass frost
    //    (pre-rendered once at 1/4 resolution so non-libglass compositors never pay per-frame radius-34 blur!)
    if (self->wallpaper) {
        const int iw = std::max(1, static_cast<int>(std::lround(w)));
        const int ih = std::max(1, static_cast<int>(std::lround(h)));
        const gboolean dark_b = dark ? TRUE : FALSE;

        if (!self->blurred_wallpaper_cache ||
            self->blurred_cache_dark != dark_b ||
            std::abs(self->blurred_cache_w - iw) > 4 ||
            std::abs(self->blurred_cache_h - ih) > 4) {
            g_clear_object(&self->blurred_wallpaper_cache);

            float mon_w = 1920.0f;
            float mon_h = 1080.0f;
            GtkNative* native = gtk_widget_get_native(widget);
            GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
            if (native) {
                if (GdkSurface* surface = gtk_native_get_surface(native)) {
                    if (GdkDisplay* display = gdk_surface_get_display(surface)) {
                        if (GdkMonitor* mon = gdk_display_get_monitor_at_surface(display, surface)) {
                            GdkRectangle geom{};
                            gdk_monitor_get_geometry(mon, &geom);
                            if (geom.width > 0 && geom.height > 0) {
                                mon_w = static_cast<float>(geom.width);
                                mon_h = static_cast<float>(geom.height);
                            }
                        }
                    }
                }
            }
            mon_w = std::max(mon_w, w);
            mon_h = std::max(mon_h, h);

            const float tex_nat_w = static_cast<float>(std::max(1, gdk_texture_get_width(self->wallpaper)));
            const float tex_nat_h = static_cast<float>(std::max(1, gdk_texture_get_height(self->wallpaper)));
            const float scale = std::max(mon_w / tex_nat_w, mon_h / tex_nat_h);
            const float draw_w = tex_nat_w * scale;
            const float draw_h = tex_nat_h * scale;
            const float draw_x = (mon_w - draw_w) * 0.5f;
            const float draw_y = (mon_h - draw_h) * 0.5f;

            if (renderer) {
                constexpr float kDownscale = 0.25f;
                const float cw = std::max(8.0f, std::round(w * kDownscale));
                const float ch = std::max(8.0f, std::round(h * kDownscale));
                GtkSnapshot* cache_snap = gtk_snapshot_new();
                const graphene_rect_t cache_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, cw, ch);
                gtk_snapshot_push_clip(cache_snap, &cache_rect);
                {
                    const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.34f : 1.22f);
                    const graphene_vec4_t zero_offset = *graphene_vec4_zero();
                    gtk_snapshot_push_color_matrix(cache_snap, &sat, &zero_offset);
                    gtk_snapshot_push_blur(cache_snap, 34.0 * kDownscale);

                    const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(-16.0f, -16.0f, cw + 32.0f, ch + 32.0f);
                    gtk_snapshot_append_color(cache_snap, &base_bg, &pad_rect);

                    const graphene_rect_t tex_rect = GRAPHENE_RECT_INIT(
                        draw_x * kDownscale, draw_y * kDownscale, draw_w * kDownscale, draw_h * kDownscale);
                    gtk_snapshot_append_texture(cache_snap, self->wallpaper, &tex_rect);

                    gtk_snapshot_pop(cache_snap); // blur
                    gtk_snapshot_pop(cache_snap); // color matrix
                }
                gtk_snapshot_pop(cache_snap); // clip

                if (GskRenderNode* node = gtk_snapshot_free_to_node(cache_snap)) {
                    self->blurred_wallpaper_cache = gsk_renderer_render_texture(renderer, node, &cache_rect);
                    self->blurred_cache_dark = dark_b;
                    self->blurred_cache_w = iw;
                    self->blurred_cache_h = ih;
                    gsk_render_node_unref(node);
                }
            }
        }
    }

    // Non-wallpaper / non-libglass fallback: crisp pure white in Light Mode, dark slate in Dark Mode.
    if (!self->wallpaper || !self->blurred_wallpaper_cache) {
        const graphene_point_t p0 = GRAPHENE_POINT_INIT(0.0f, 0.0f);
        const graphene_point_t p1 = GRAPHENE_POINT_INIT(0.0f, h);
        const GskColorStop light_fallback_stops[3] = {
            {0.0f,  GdkRGBA{1.000f, 1.000f, 1.000f, 1.0f}},
            {0.50f, GdkRGBA{0.996f, 0.996f, 0.998f, 1.0f}},
            {1.0f,  GdkRGBA{0.992f, 0.992f, 0.995f, 1.0f}},
        };
        const GskColorStop dark_fallback_stops[3] = {
            {0.0f,  GdkRGBA{23.0f / 255.0f, 24.0f / 255.0f, 29.0f / 255.0f, 0.96f}},
            {0.50f, GdkRGBA{20.0f / 255.0f, 21.0f / 255.0f, 25.0f / 255.0f, 0.96f}},
            {1.0f,  GdkRGBA{17.0f / 255.0f, 18.0f / 255.0f, 22.0f / 255.0f, 0.96f}},
        };
        gtk_snapshot_append_linear_gradient(
            snapshot, &rect, &p0, &p1, dark ? dark_fallback_stops : light_fallback_stops, 3);

        const graphene_rect_t right_rim = GRAPHENE_RECT_INIT(w - 1.0f, 0.0f, 1.0f, h);
        const GdkRGBA right_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.08f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.08f};
        gtk_snapshot_append_color(snapshot, &right_col, &right_rim);

        if (self->child && gtk_widget_get_visible(self->child)) {
            gtk_widget_snapshot_child(widget, self->child, snapshot);
        }
        return;
    }

    // Wallpaper glass mode (when desktop wallpaper texture is active)
    gtk_snapshot_append_color(snapshot, &base_bg, &rect);
    gtk_snapshot_append_texture(snapshot, self->blurred_wallpaper_cache, &rect);

    // 3. Translucent Liquid Glass tint scrim for crisp tab legibility
    {
        const graphene_point_t p0 = GRAPHENE_POINT_INIT(0.0f, 0.0f);
        const graphene_point_t p1 = GRAPHENE_POINT_INIT(0.0f, h);
        const GskColorStop dark_stops[3] = {
            {0.0f,  GdkRGBA{0.00f, 0.00f, 0.00f, 0.56f}},
            {0.50f, GdkRGBA{0.00f, 0.00f, 0.01f, 0.60f}},
            {1.0f,  GdkRGBA{0.00f, 0.00f, 0.00f, 0.66f}},
        };
        const GskColorStop light_stops[3] = {
            {0.0f,  GdkRGBA{1.000f, 1.000f, 1.000f, 0.965f}},
            {0.50f, GdkRGBA{1.000f, 1.000f, 1.000f, 0.972f}},
            {1.0f,  GdkRGBA{1.000f, 1.000f, 1.000f, 0.980f}},
        };
        gtk_snapshot_append_linear_gradient(
            snapshot, &rect, &p0, &p1, dark ? dark_stops : light_stops, 3);
    }

    // 4. Subtle top, left & right Liquid Glass hairline rims
    {
        const graphene_rect_t top_rim = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, 1.0f);
        const GdkRGBA top_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.08f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.82f};
        gtk_snapshot_append_color(snapshot, &top_col, &top_rim);

        const graphene_rect_t left_rim = GRAPHENE_RECT_INIT(0.0f, 0.0f, 1.0f, h);
        const GdkRGBA left_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.055f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.65f};
        gtk_snapshot_append_color(snapshot, &left_col, &left_rim);

        const graphene_rect_t right_rim = GRAPHENE_RECT_INIT(w - 1.0f, 0.0f, 1.0f, h);
        const GdkRGBA right_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.08f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.085f};
        gtk_snapshot_append_color(snapshot, &right_col, &right_rim);
    }

    // 5. Snapshot vertical tabs & sidebar chrome cleanly on top
    if (self->child && gtk_widget_get_visible(self->child)) {
        gtk_widget_snapshot_child(widget, self->child, snapshot);
    }
}

static void
orion_wallpaper_glass_dispose(GObject* object)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(object);
    if (self->power_listener_id != 0) {
        cirrus::power::unsubscribe(self->power_listener_id);
        self->power_listener_id = 0;
    }
    disconnect_window_watchers(self);
    g_weak_ref_clear(&self->watched_window_ref);
    g_weak_ref_clear(&self->watched_toplevel_ref);
    if (self->shm_slot >= 0) {
        if (LibGlassClient* client = get_libglass_client()) {
            libglass_clear_slot(client, self->shm_slot);
        }
        self->shm_slot = -1;
    }
    if (self->reload_timeout_id) {
        g_source_remove(self->reload_timeout_id);
        self->reload_timeout_id = 0;
    }
    if (self->resize_resync_idle_id) {
        g_source_remove(self->resize_resync_idle_id);
        self->resize_resync_idle_id = 0;
    }
    if (self->content_refresh_id) {
        g_source_remove(self->content_refresh_id);
        self->content_refresh_id = 0;
    }
    g_weak_ref_clear(&self->content_source_ref);
    g_clear_object(&self->content_reflection_cache);
    if (self->state_monitor) {
        g_file_monitor_cancel(self->state_monitor);
        g_clear_object(&self->state_monitor);
    }
    if (self->config_monitor) {
        g_file_monitor_cancel(self->config_monitor);
        g_clear_object(&self->config_monitor);
    }
    g_clear_object(&self->wallpaper);
    g_clear_object(&self->blurred_wallpaper_cache);
    g_clear_pointer(&self->child, gtk_widget_unparent);
    G_OBJECT_CLASS(orion_wallpaper_glass_parent_class)->dispose(object);
}

static void
orion_wallpaper_glass_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(object);
    switch (prop_id) {
        case WG_PROP_CHILD:
            g_value_set_object(value, self->child);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_wallpaper_glass_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(object);
    switch (prop_id) {
        case WG_PROP_CHILD:
            orion_wallpaper_glass_set_child(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_wallpaper_glass_class_init(OrionWallpaperGlassClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = orion_wallpaper_glass_dispose;
    object_class->get_property = orion_wallpaper_glass_get_property;
    object_class->set_property = orion_wallpaper_glass_set_property;

    widget_class->measure = orion_wallpaper_glass_measure;
    widget_class->size_allocate = orion_wallpaper_glass_size_allocate;
    widget_class->map = orion_wallpaper_glass_map;
    widget_class->unmap = orion_wallpaper_glass_unmap;
    widget_class->snapshot = orion_wallpaper_glass_snapshot;

    wg_properties[WG_PROP_CHILD] = g_param_spec_object(
        "child", nullptr, nullptr, GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, WG_N_PROPS, wg_properties);
}

static void
orion_wallpaper_glass_init(OrionWallpaperGlass* self)
{
    self->surface_id = next_sidebar_surface_id();
    self->shm_slot = -1;
    self->compositor_glass_active = FALSE;
    self->last_shm_check_us = 0;
    self->blurred_wallpaper_cache = nullptr;
    self->blurred_cache_dark = FALSE;
    self->blurred_cache_w = 0;
    self->blurred_cache_h = 0;
    self->last_synced_dark = FALSE;
    self->material = ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS;
    g_weak_ref_init(&self->content_source_ref, nullptr);
    self->content_reflection_cache = nullptr;
    self->content_cache_w = 0;
    self->content_cache_h = 0;
    self->content_cache_dark = FALSE;
    self->content_refresh_id = 0;
    self->content_reflection_dirty = TRUE;
    self->snapshotting_content = FALSE;
    self->last_content_capture_us = 0;
    self->wallpaper_load_attempted = FALSE;
    g_weak_ref_init(&self->watched_window_ref, nullptr);
    self->window_active_handler_id = 0;
    g_weak_ref_init(&self->watched_toplevel_ref, nullptr);
    self->toplevel_state_handler_id = 0;
    self->surface_width_handler_id = 0;
    self->surface_height_handler_id = 0;
    self->resize_resync_idle_id = 0;
    self->power_listener_id = cirrus::power::subscribe([self](const cirrus::power::PowerState&) {
        sync_content_refresh_timer(self);
        gtk_widget_queue_draw(GTK_WIDGET(self));
    });
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
    setup_wallpaper_monitors(self);
    if (AdwStyleManager* mgr = adw_style_manager_get_default()) {
        g_signal_connect_object(
            mgr,
            "notify::dark",
            G_CALLBACK(+[](AdwStyleManager*, GParamSpec*, gpointer user_data) {
                OrionWallpaperGlass* glass = ORION_WALLPAPER_GLASS(user_data);
                if (glass->compositor_glass_active) {
                    sync_compositor_glass_state(glass, false);
                }
                gtk_widget_queue_draw(GTK_WIDGET(glass));
            }),
            self,
            G_CONNECT_DEFAULT);
    }
}

OrionWallpaperGlass*
orion_wallpaper_glass_new(void)
{
    return ORION_WALLPAPER_GLASS(g_object_new(ORION_TYPE_WALLPAPER_GLASS, nullptr));
}

void
orion_wallpaper_glass_set_child(OrionWallpaperGlass* self, GtkWidget* child)
{
    g_return_if_fail(ORION_IS_WALLPAPER_GLASS(self));
    if (self->child == child) return;

    g_clear_pointer(&self->child, gtk_widget_unparent);
    self->child = child;
    if (self->child) {
        gtk_widget_set_parent(self->child, GTK_WIDGET(self));
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), wg_properties[WG_PROP_CHILD]);
}

GtkWidget*
orion_wallpaper_glass_get_child(OrionWallpaperGlass* self)
{
    g_return_val_if_fail(ORION_IS_WALLPAPER_GLASS(self), nullptr);
    return self->child;
}

void
orion_wallpaper_glass_set_material(OrionWallpaperGlass* self, OrionSidebarMaterial material)
{
    g_return_if_fail(ORION_IS_WALLPAPER_GLASS(self));
    if (self->material == material) return;
    self->material = material;
    g_clear_object(&self->content_reflection_cache);
    self->last_content_capture_us = 0;
    self->content_reflection_dirty = TRUE;
    if (material != ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS) {
        release_wallpaper_textures(self);
    }
    self->last_shm_check_us = g_get_monotonic_time();
    sync_compositor_glass_state(self, false);
    sync_content_refresh_timer(self);
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

OrionSidebarMaterial
orion_wallpaper_glass_get_material(OrionWallpaperGlass* self)
{
    g_return_val_if_fail(ORION_IS_WALLPAPER_GLASS(self), ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS);
    return self->material;
}

void
orion_wallpaper_glass_set_content_source(OrionWallpaperGlass* self, GtkWidget* content_source)
{
    g_return_if_fail(ORION_IS_WALLPAPER_GLASS(self));
    g_weak_ref_set(&self->content_source_ref, content_source);
    g_clear_object(&self->content_reflection_cache);
    self->last_content_capture_us = 0;
    self->content_reflection_dirty = TRUE;
    if (self->material == ORION_SIDEBAR_MATERIAL_CONTENT_GLASS) {
        schedule_content_reflection_oneshot(self);
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

void
orion_wallpaper_glass_invalidate_content_reflection(OrionWallpaperGlass* self)
{
    g_return_if_fail(ORION_IS_WALLPAPER_GLASS(self));
    if (self->material != ORION_SIDEBAR_MATERIAL_CONTENT_GLASS) {
        return;
    }
    if (cirrus::power::should_save_power()) {
        return;
    }
    self->content_reflection_dirty = TRUE;
    schedule_content_reflection_oneshot(self);
}
