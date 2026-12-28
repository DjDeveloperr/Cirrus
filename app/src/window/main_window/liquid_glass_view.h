#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>

G_BEGIN_DECLS

#define ORION_TYPE_LIQUID_GLASS_VIEW (orion_liquid_glass_view_get_type())
G_DECLARE_FINAL_TYPE(OrionLiquidGlassView, orion_liquid_glass_view, ORION, LIQUID_GLASS_VIEW, GtkWidget)

OrionLiquidGlassView* orion_liquid_glass_view_new(void);

void orion_liquid_glass_view_set_content(OrionLiquidGlassView* self, GtkWidget* content);
GtkWidget* orion_liquid_glass_view_get_content(OrionLiquidGlassView* self);

void orion_liquid_glass_view_set_top_bar(OrionLiquidGlassView* self, GtkWidget* top_bar);
GtkWidget* orion_liquid_glass_view_get_top_bar(OrionLiquidGlassView* self);

void orion_liquid_glass_view_set_extend_content_to_top_edge(OrionLiquidGlassView* self, gboolean extend);
gboolean orion_liquid_glass_view_get_extend_content_to_top_edge(OrionLiquidGlassView* self);
float orion_liquid_glass_view_get_visible_top_bar_height(OrionLiquidGlassView* self);

// Sets GPU-composited rubberband overscroll translation (in logical pixels) applied to content.
void orion_liquid_glass_view_set_overscroll_offset(OrionLiquidGlassView* self, double offset_x, double offset_y);
double orion_liquid_glass_view_get_overscroll_offset_y(OrionLiquidGlassView* self);

// Sets the seamless page background color shown behind rubberband overscroll (pass NULL for theme default).
void orion_liquid_glass_view_set_overscroll_background(OrionLiquidGlassView* self, const GdkRGBA* color);

// Sets independent seamless page edge background colors shown behind rubberband overscroll
// (top pull-down, bottom pull-up, left/right side-swipe; pass NULL to fall back to theme/top default).
void orion_liquid_glass_view_set_overscroll_edge_backgrounds(
    OrionLiquidGlassView* self,
    const GdkRGBA* top_color,
    const GdkRGBA* bottom_color,
    const GdkRGBA* side_color);

// Sets the seamless page top-edge background color painted behind the titlebar strip
// (pass NULL for theme default — deep black in dark mode, crisp white in light mode).
void orion_liquid_glass_view_set_bar_background(OrionLiquidGlassView* self, const GdkRGBA* color);

// Sets GPU-composited finger-tracked pinch-out scale (1.0 = normal, < 1.0 = shrinking toward Tab Overview).
void orion_liquid_glass_view_set_pinch_scale(OrionLiquidGlassView* self, double scale);
double orion_liquid_glass_view_get_pinch_scale(OrionLiquidGlassView* self);

// Marks an active Tab Overview open/close animation so the underlying view skips
// expensive offscreen backdrop blur work while AdwTabOverview is zooming on top.
void orion_liquid_glass_view_set_overview_transition(OrionLiquidGlassView* self, gboolean active);

// Renders a real-time GPU Cirrus Liquid Glass card sampling bg_node at rect.
void orion_liquid_glass_append_card(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    gboolean dark);

// Pre-renders a 0.25x downscaled blurred backdrop texture of bg_node covering
// [0, 0, viewport_w, viewport_h] for zero-blur-pass reuse across frames while a
// dialog or CommandBar is open. Caller owns the returned GdkTexture (or NULL).
GdkTexture* orion_liquid_glass_render_card_backdrop(
    GskRenderer* renderer,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    gboolean dark);

// Renders a Cirrus Liquid Glass card sampling cached_blur_tex when non-NULL,
// falling back to live 0.25x downscaled blur of bg_node otherwise.
void orion_liquid_glass_append_card_with_backdrop(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    GdkTexture* cached_blur_tex,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    gboolean dark);

typedef enum {
    ORION_SIDEBAR_MATERIAL_DESKTOP_GLASS = 0,
    ORION_SIDEBAR_MATERIAL_CONTENT_GLASS = 1,
    ORION_SIDEBAR_MATERIAL_SOLID = 2,
} OrionSidebarMaterial;

#define ORION_TYPE_WALLPAPER_GLASS (orion_wallpaper_glass_get_type())
G_DECLARE_FINAL_TYPE(OrionWallpaperGlass, orion_wallpaper_glass, ORION, WALLPAPER_GLASS, GtkWidget)

OrionWallpaperGlass* orion_wallpaper_glass_new(void);
void orion_wallpaper_glass_set_child(OrionWallpaperGlass* self, GtkWidget* child);
GtkWidget* orion_wallpaper_glass_get_child(OrionWallpaperGlass* self);
void orion_wallpaper_glass_set_material(OrionWallpaperGlass* self, OrionSidebarMaterial material);
OrionSidebarMaterial orion_wallpaper_glass_get_material(OrionWallpaperGlass* self);
void orion_wallpaper_glass_set_content_source(OrionWallpaperGlass* self, GtkWidget* content_source);
void orion_wallpaper_glass_invalidate_content_reflection(OrionWallpaperGlass* self);

G_END_DECLS
