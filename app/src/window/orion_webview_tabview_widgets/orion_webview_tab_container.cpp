#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <sstream>

#include <common/src/defer.h>

#include "app.h"

#include "data_item/back_forward_list.h"

#include "window/main_window/orion_window_iface.h"
#include "window/main_window/main_window.h"

#include "orion_webview_tab_container.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

#define BLUR_RADIUS 5.0

namespace {
    struct CppWrapper
    {
        orion::TabId tab_id;
        orion::TabId parent_id;
        std::vector<orion::gtk::GObjectPtr> property_bindings;
        orion::UnixTimeUtc64 last_active_time;
        std::string thumbnail_captured_uri;
        std::string thumbnail_inflight_uri;
        std::string last_known_uri;
        uint64_t thumbnail_generation = 1;
        uint64_t thumbnail_captured_generation = 0;
        uint64_t thumbnail_inflight_generation = 0;
        bool last_known_is_loading = false;
        bool last_known_reader_mode_enabled = false;
    };
}

struct _OrionWebviewTabContainer
{
	GtkWidget parent;

    GtkGraphicsOffload* graphics_offload;
    
    GWeakRef* previous_window_weak;

    GdkTexture* preview_texture;
    GdkTexture* overview_thumbnail;
    GCancellable* thumbnail_cancellable;
    guint thumbnail_prewarm_timer_id;
    GWeakRef tab_page_ref;
    GWeakRef suspended_watched_content_ref;
    gulong suspended_notify_handler_id;
    gboolean overview_mode;
    
    double seq_num;

    bool nested_tabs_expandable;
    bool group_expanded;
    int indent;

    CppWrapper cpp_data;
};

enum {
    PROP_0,
    PROP_ID,
    PROP_PARENT_ID,
    PROP_TAB_TITLE,
    PROP_ICON,
    PROP_IS_LOADING,
    PROP_SEQ_NUM,
    PROP_NESTED_TABS_EXPANDABLE,
    PROP_INDENT,
    PROP_URI,
    PROP_CAN_GO_BACK,
    PROP_CAN_GO_FORWARD,
    PROP_IS_READERABLE,
    PROP_READER_MODE_ENABLED,
    PROP_IS_PLAYING_AUDIO,
    PROP_IS_MUTED,
    PROP_IS_CAPTURING_CAMERA,
    PROP_IS_CAPTURING_MICROPHONE,
    PROP_IS_CAPTURING_DISPLAY,
    PROP_IS_CAPTURING_MEDIA,
    PROP_TLS_STATUS,
    PROP_BACK_LIST,
    PROP_FORWARD_LIST,
    N_PROPS,
};

static GParamSpec* obj_properties[N_PROPS];

G_DEFINE_TYPE(OrionWebviewTabContainer, orion_webview_tab_container, GTK_TYPE_WIDGET)

OrionWebviewTabContent*
orion_webview_tab_container_get_content(OrionWebviewTabContainer* container)
{
    GtkWidget* child = gtk_graphics_offload_get_child(container->graphics_offload);
    if(child)
    {
        return ORION_WEBVIEW_TAB_CONTENT(child);
    }
    else
    {
        OrionWebviewTabContent* content = orion_app_get_shared_tab(ORION_APP(g_application_get_default()), container->cpp_data.tab_id);
        if (!content) {
            orion::log_verbose("orion_webview_tab_container_get_content: no content found for tab id %ld",
                container->cpp_data.tab_id.value);
        }
        //g_assert(content);
        return(content);
    }
}

OrionWebviewTabContainer*
orion_webview_tab_container_new(orion::TabId id, double seq_num)
{
    return static_cast<OrionWebviewTabContainer*>(g_object_new(ORION_WEBVIEW_TAB_CONTAINER_TYPE, "id", id.value, "seq-num", seq_num, NULL));
}


static void
orion_webview_tab_container_remove_child_content(OrionWebviewTabContainer* container, OrionWebviewTabContent* /*content*/)
{
    defer([go = container->graphics_offload]{ gtk_graphics_offload_set_child(go, NULL); });
    GtkNative *native = gtk_widget_get_native(GTK_WIDGET(container));
    if (!native) return;
    
    GskRenderer *renderer = gtk_native_get_renderer(native);
    if (!renderer) return;

    const float width = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(container)));
    const float height = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(container)));
    if (width <= 1.0f || height <= 1.0f) return;

    // Downscale placeholder snapshot to 0.25x before blurring (16x less VRAM & blur compute time).
    constexpr float kPlaceholderScale = 0.25f;
    const float scaled_w = std::max(1.0f, std::round(width * kPlaceholderScale));
    const float scaled_h = std::max(1.0f, std::round(height * kPlaceholderScale));
    const float scaled_blur = static_cast<float>(BLUR_RADIUS) * kPlaceholderScale;

    GtkSnapshot* snapshot = gtk_snapshot_new();
    gtk_snapshot_scale(snapshot, scaled_w / width, scaled_h / height);
    gtk_widget_snapshot_child(GTK_WIDGET(container), GTK_WIDGET(container->graphics_offload), snapshot);
    GskRenderNode* raw_node = gtk_snapshot_free_to_node(snapshot);
    if (!raw_node) return;

    const graphene_rect_t small_viewport = GRAPHENE_RECT_INIT(0.0f, 0.0f, scaled_w, scaled_h);
    GdkTexture* small_texture = gsk_renderer_render_texture(renderer, raw_node, &small_viewport);
    gsk_render_node_unref(raw_node);
    if (!small_texture) return;
    defer([small_texture]{ g_object_unref(small_texture); });

    GskRenderNode* node = gsk_texture_node_new(small_texture, &small_viewport);
    if (node)
    {
        {
            graphene_matrix_t matrix;
            graphene_vec4_t offset;
            //calculates a matrix that is equal to c*identity matrix + (1-c)*grayscale matrix
            float c = 0.3f;
            //luminosity weights proportional to human perception
            float lr = 0.21f; float lg = 0.72f; float lb = 0.07f;
            float r = (1-c)*lr; float g = (1-c)*lg; float b = (1-c)*lb; 

            //the original color in the render node is treated as a vector (R, G, B, A)
            //is multiplied by a transposition of this matrix, producing a desaturated image
            //(for more information, look up gtk_snapshot_push_color_matrix)
            float matrix_data[] = {
                r+c,   r,   r, 0.0,
                g, g+c,   g, 0.0,
                b,   b, b+c, 0.0,
                0.0, 0.0, 0.0, 1.0
            };
            graphene_matrix_init_from_float (&matrix, matrix_data);
            graphene_vec4_init (&offset, 0, 0, 0, 0);
            
            GskRenderNode* tmp = gsk_color_matrix_node_new(node, &matrix, &offset);
            gsk_render_node_unref(node);
            node = tmp;
        }
        {
            float sx = (scaled_w + 2.0f * scaled_blur) / scaled_w;
            float sy = (scaled_h + 2.0f * scaled_blur) / scaled_h;
            graphene_point_t margin_offset = {.x = -scaled_blur, .y = -scaled_blur};

            //stretches the image out past the viewport to then cut off edges that get blurred with the usually black empty space background
            GskTransform* transform = gsk_transform_scale(gsk_transform_translate(NULL, &margin_offset), sx, sy);
            defer([transform]{ gsk_transform_unref(transform); });

            GskRenderNode* tmp = gsk_transform_node_new(node, transform);
            gsk_render_node_unref(node);
            node = tmp;
        }
        {
            GskRenderNode* tmp = gsk_blur_node_new(node, scaled_blur);
            gsk_render_node_unref(node);
            node = tmp;
        }

        g_clear_object(&container->preview_texture);
        container->preview_texture = gsk_renderer_render_texture(renderer, node, &small_viewport);

        gsk_render_node_unref(node);
    }
}

static void
notify_overview_thumbnail_changed(OrionWebviewTabContainer* container);

static void
clear_container_thumbnails(OrionWebviewTabContainer* container)
{
    if (!container) return;
    if (container->thumbnail_cancellable) {
        g_cancellable_cancel(container->thumbnail_cancellable);
        g_clear_object(&container->thumbnail_cancellable);
    }
    container->cpp_data.thumbnail_captured_uri.clear();
    container->cpp_data.thumbnail_inflight_uri.clear();
    container->cpp_data.thumbnail_captured_generation = 0;
    container->cpp_data.thumbnail_inflight_generation = 0;
    container->cpp_data.thumbnail_generation++;
    const bool had_thumb = (container->overview_thumbnail != nullptr);
    g_clear_object(&container->overview_thumbnail);
    g_clear_object(&container->preview_texture);
    if (had_thumb) {
        notify_overview_thumbnail_changed(container);
    }
}

static bool
is_overview_thumbnail_up_to_date(OrionWebviewTabContainer* container, const std::string& current_uri)
{
    if (!container || !container->overview_thumbnail) return false;
    return container->cpp_data.thumbnail_captured_generation == container->cpp_data.thumbnail_generation &&
        container->cpp_data.thumbnail_captured_uri == current_uri;
}

static void
on_content_is_suspended_notify(
    OrionWebviewTabContent* content,
    GParamSpec* /*pspec*/,
    gpointer user_data)
{
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(user_data);
    if (orion_webview_tab_content_get_is_suspended(content)) {
        clear_container_thumbnails(container);
    }
}

static void
disconnect_suspended_content_watcher(OrionWebviewTabContainer* container)
{
    if (auto* prev = static_cast<GObject*>(g_weak_ref_get(&container->suspended_watched_content_ref))) {
        if (container->suspended_notify_handler_id != 0) {
            g_signal_handler_disconnect(prev, container->suspended_notify_handler_id);
        }
        g_object_unref(prev);
    }
    container->suspended_notify_handler_id = 0;
    g_weak_ref_set(&container->suspended_watched_content_ref, nullptr);
}

void
orion_webview_tab_container_set_child_content(OrionWebviewTabContainer* container, OrionWebviewTabContent* content)
{
    if(content)
    {
        bool already_is_child = false;
        if(GtkWidget* child = gtk_graphics_offload_get_child(container->graphics_offload))
        {
            if(static_cast<gpointer>(child) != content)
            {
                orion::log_debug("orion_webview_tab_container_set_child_content: container already has different child");
                orion::log_debug("container tab id: %ld", container->cpp_data.tab_id.value);
                bool is_content = ORION_IS_WEBVIEW_TAB_CONTENT(content);
                orion::log_debug("child is content: %d", is_content);
                if(is_content)
                {
                    orion::log_debug("content tab id: %ld", orion_webview_tab_content_get_id(ORION_WEBVIEW_TAB_CONTENT(child)).value);
                }
                disconnect_suspended_content_watcher(container);
                gtk_widget_unparent(GTK_WIDGET(child));
            }
            else
            {
                already_is_child = true;
            }
        }
        if(!already_is_child)
        {
            auto& property_bindings = container->cpp_data.property_bindings;
            property_bindings.clear();
            disconnect_suspended_content_watcher(container);
            g_object_ref(content);
            defer([content](){ g_object_unref(content); });
            GtkWidget* parent = gtk_widget_get_ancestor(GTK_WIDGET(content), ORION_WEBVIEW_TAB_CONTAINER_TYPE);
            if(parent)
            {
                //if this spot ever crashes, it is highly likely that content has an invalid parent
                //because a different container did not unparent correctly upon its destruction
                assert(ORION_IS_WEBVIEW_TAB_CONTAINER(parent));
                orion_webview_tab_container_remove_child_content(ORION_WEBVIEW_TAB_CONTAINER(parent), content);
            }
            gtk_graphics_offload_set_child(container->graphics_offload, GTK_WIDGET(content));
            container->cpp_data.thumbnail_generation++;
            g_weak_ref_set(&container->suspended_watched_content_ref, content);
            container->suspended_notify_handler_id = g_signal_connect(
                content, "notify::is-suspended", G_CALLBACK(on_content_is_suspended_notify), container);
            if (orion_webview_tab_content_get_is_suspended(content))
            {
                clear_container_thumbnails(container);
            }
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "id", container, "id", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "tab-title", container, "tab-title", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "icon", container, "icon", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-loading", container, "is-loading", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "uri", container, "uri", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "can-go-back", container, "can-go-back", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "can-go-forward", container, "can-go-forward", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-readerable", container, "is-readerable", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "reader-mode-enabled", container, "reader-mode-enabled", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-playing-audio", container, "is-playing-audio", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-muted", container, "is-muted", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-capturing-camera", container, "is-capturing-camera", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-capturing-microphone", container, "is-capturing-microphone", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-capturing-display", container, "is-capturing-display", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "is-capturing-media", container, "is-capturing-media", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "tls-status", container, "tls-status", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "back-list", container, "back-list", G_BINDING_SYNC_CREATE))));
            property_bindings.emplace_back(G_OBJECT(g_object_ref(g_object_bind_property(content, "forward-list", container, "forward-list", G_BINDING_SYNC_CREATE))));

            GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(container));
            if (root && MAIN_IS_WINDOW(root))
            {
                MainWindow* win = MAIN_WINDOW(root);
                if (main_window_get_current_tab_id(win) == container->cpp_data.tab_id)
                {
                    main_window_sync_trackpad_gestures(win);
                }
            }
        }
    }
    else
    {
        disconnect_suspended_content_watcher(container);
        std::vector<GtkWidget*> children;
        for(GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(container->graphics_offload)); GTK_IS_WIDGET(child); child = gtk_widget_get_next_sibling(child))
        {
            children.push_back(child);
        }
        for(auto child : children)
        {
            gtk_widget_unparent(child);
        }
    }
}

static void
notify_overview_thumbnail_changed(OrionWebviewTabContainer* container)
{
    if (!container) return;
    AdwTabPage* page = ADW_TAB_PAGE(g_weak_ref_get(&container->tab_page_ref));
    if (page) {
        adw_tab_page_invalidate_thumbnail(page);
    }
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(container));
    if (root && MAIN_IS_WINDOW(root) && main_window_is_tab_overview_open(MAIN_WINDOW(root))) {
        main_window_refresh_tab_overview_thumbnail_for_page(MAIN_WINDOW(root), page);
    }
    if (page) {
        g_object_unref(page);
    }
    if (container->overview_mode) {
        gtk_widget_queue_draw(GTK_WIDGET(container));
    }
}

static GdkTexture*
downscale_overview_texture(GtkWidget* widget, GdkTexture* src)
{
    if (!src) return nullptr;
    const int src_w = gdk_texture_get_width(src);
    const int src_h = gdk_texture_get_height(src);
    constexpr int kMaxThumbWidth = 480;
    if (src_w <= kMaxThumbWidth) {
        return g_object_ref(src);
    }

    GtkNative* native = widget ? gtk_widget_get_native(widget) : nullptr;
    GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
    if (!renderer) {
        return g_object_ref(src);
    }

    const float scale = static_cast<float>(kMaxThumbWidth) / static_cast<float>(src_w);
    const float dst_w = static_cast<float>(kMaxThumbWidth);
    const float dst_h = std::max(1.0f, std::round(static_cast<float>(src_h) * scale));
    const graphene_rect_t bounds = GRAPHENE_RECT_INIT(0.0f, 0.0f, dst_w, dst_h);

    GtkSnapshot* snap = gtk_snapshot_new();
    gtk_snapshot_append_scaled_texture(snap, src, GSK_SCALING_FILTER_LINEAR, &bounds);
    GskRenderNode* node = gtk_snapshot_free_to_node(snap);
    if (!node) {
        return g_object_ref(src);
    }
    GdkTexture* scaled = gsk_renderer_render_texture(renderer, node, &bounds);
    gsk_render_node_unref(node);
    return scaled ? scaled : g_object_ref(src);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
struct OverviewSnapshotCtx {
    GWeakRef container_weak;
    uint64_t generation = 0;
    std::string uri;
};

static void
on_overview_snapshot_ready(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    auto* ctx = static_cast<OverviewSnapshotCtx*>(user_data);
    GError* err = nullptr;
    GdkTexture* texture = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(source_object), res, &err);
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(g_weak_ref_get(&ctx->container_weak));
    const uint64_t captured_gen = ctx->generation;
    std::string captured_uri = std::move(ctx->uri);
    g_weak_ref_clear(&ctx->container_weak);
    delete ctx;

    if (container && container->cpp_data.thumbnail_inflight_generation == captured_gen &&
        container->cpp_data.thumbnail_inflight_uri == captured_uri) {
        container->cpp_data.thumbnail_inflight_generation = 0;
        container->cpp_data.thumbnail_inflight_uri.clear();
        g_clear_object(&container->thumbnail_cancellable);
    }

    if (err) {
        g_clear_error(&err);
        if (texture) g_object_unref(texture);
        if (container) g_object_unref(container);
        return;
    }

    if (container && texture) {
        if (gdk_texture_get_width(texture) > 8 && gdk_texture_get_height(texture) > 8) {
            GdkTexture* thumb = downscale_overview_texture(GTK_WIDGET(container), texture);
            g_object_unref(texture);
            g_clear_object(&container->overview_thumbnail);
            container->overview_thumbnail = thumb; // takes ownership
            if (captured_gen == container->cpp_data.thumbnail_generation) {
                container->cpp_data.thumbnail_captured_generation = captured_gen;
                container->cpp_data.thumbnail_captured_uri = std::move(captured_uri);
            }
            notify_overview_thumbnail_changed(container);
        } else {
            g_object_unref(texture);
        }
    } else if (texture) {
        g_object_unref(texture);
    }

    if (container) {
        g_object_unref(container);
    }
}
#endif

void
orion_webview_tab_container_set_tab_page(OrionWebviewTabContainer* container, AdwTabPage* page)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container));
    g_weak_ref_set(&container->tab_page_ref, page);
}

void
orion_webview_tab_container_set_overview_mode(OrionWebviewTabContainer* container, gboolean active)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container));
    active = !!active;
    if (container->overview_mode != active) {
        container->overview_mode = active;
        if (active && gtk_widget_get_mapped(GTK_WIDGET(container))) {
            orion_webview_tab_container_capture_thumbnail(container);
        }
        gtk_widget_queue_draw(GTK_WIDGET(container));
    }
}

GdkTexture*
orion_webview_tab_container_get_overview_thumbnail(OrionWebviewTabContainer* container)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container), nullptr);
    return container->overview_thumbnail;
}

void
orion_webview_tab_container_cancel_scheduled_thumbnail_capture(OrionWebviewTabContainer* container)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container));
    if (container->thumbnail_prewarm_timer_id != 0) {
        g_source_remove(container->thumbnail_prewarm_timer_id);
        container->thumbnail_prewarm_timer_id = 0;
    }
}

void
orion_webview_tab_container_schedule_thumbnail_capture(OrionWebviewTabContainer* container, guint delay_ms)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container));
    // Never schedule proactive GPU snapshot readbacks while Tab Overview is closed.
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(container));
    const bool overview_open = container->overview_mode ||
        (root && MAIN_IS_WINDOW(root) && main_window_is_tab_overview_open(MAIN_WINDOW(root)));
    if (!overview_open) {
        return;
    }
    if (OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container)) {
        const std::string current_uri = orion_webview_tab_content_get_uri(content).uri();
        if (is_overview_thumbnail_up_to_date(container, current_uri)) {
            return;
        }
    }
    orion_webview_tab_container_cancel_scheduled_thumbnail_capture(container);
    container->thumbnail_prewarm_timer_id = g_timeout_add_full(
        G_PRIORITY_LOW,
        std::max<guint>(150, delay_ms),
        [](gpointer data) -> gboolean {
            OrionWebviewTabContainer* self = ORION_WEBVIEW_TAB_CONTAINER(data);
            self->thumbnail_prewarm_timer_id = 0;
            if (!gtk_widget_get_mapped(GTK_WIDGET(self))) {
                return G_SOURCE_REMOVE;
            }
            GtkRoot* r = gtk_widget_get_root(GTK_WIDGET(self));
            const bool still_open = self->overview_mode ||
                (r && MAIN_IS_WINDOW(r) && main_window_is_tab_overview_open(MAIN_WINDOW(r)));
            if (!still_open) {
                return G_SOURCE_REMOVE;
            }
            orion_webview_tab_container_capture_thumbnail(self);
            return G_SOURCE_REMOVE;
        },
        container,
        nullptr);
}

void
orion_webview_tab_container_capture_thumbnail(OrionWebviewTabContainer* container)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container));
    orion_webview_tab_container_cancel_scheduled_thumbnail_capture(container);
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if (!content) return;
    if (orion_webview_tab_content_get_is_suspended(content)) return;

    if (orion_webview_tab_content_is_on_custom_widget(content)) {
        const std::string current_uri = orion_webview_tab_content_get_uri(content).uri();
        if (is_overview_thumbnail_up_to_date(container, current_uri)) return;
        // Pure GTK custom widget (e.g. Start Page) — render directly at thumbnail resolution
        // in a single GPU pass instead of full-resolution render + second downscale pass.
        if (!gtk_widget_get_mapped(GTK_WIDGET(content))) return;
        int w = gtk_widget_get_width(GTK_WIDGET(content));
        int h = gtk_widget_get_height(GTK_WIDGET(content));
        if (w <= 20 || h <= 20) return;
        GtkNative* native = gtk_widget_get_native(GTK_WIDGET(container));
        GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
        if (!renderer) return;

        constexpr float kMaxThumbWidth = 480.0f;
        const float scale = (static_cast<float>(w) > kMaxThumbWidth)
            ? (kMaxThumbWidth / static_cast<float>(w))
            : 1.0f;
        const float dst_w = std::max(1.0f, std::round(static_cast<float>(w) * scale));
        const float dst_h = std::max(1.0f, std::round(static_cast<float>(h) * scale));

        GtkSnapshot* snap = gtk_snapshot_new();
        if (scale < 0.999f) {
            gtk_snapshot_scale(snap, scale, scale);
        }
        gtk_widget_snapshot_child(GTK_WIDGET(container->graphics_offload), GTK_WIDGET(content), snap);
        GskRenderNode* node = gtk_snapshot_free_to_node(snap);
        if (node) {
            graphene_rect_t vp = GRAPHENE_RECT_INIT(0.0f, 0.0f, dst_w, dst_h);
            if (GdkTexture* thumb = gsk_renderer_render_texture(renderer, node, &vp)) {
                g_clear_object(&container->overview_thumbnail);
                container->overview_thumbnail = thumb;
                container->cpp_data.thumbnail_captured_generation = container->cpp_data.thumbnail_generation;
                container->cpp_data.thumbnail_captured_uri = current_uri;
                notify_overview_thumbnail_changed(container);
            }
            gsk_render_node_unref(node);
        }
        return;
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* wv = orion_webview_tab_content_get_displayed_webview(content);
    if (!wv) return;
    const char* uri = webkit_web_view_get_uri(wv);
    if (!uri || uri[0] == '\0') return;
    const std::string current_uri(uri);

    if (is_overview_thumbnail_up_to_date(container, current_uri)) {
        return;
    }
    if (container->thumbnail_cancellable &&
        container->cpp_data.thumbnail_inflight_generation == container->cpp_data.thumbnail_generation &&
        container->cpp_data.thumbnail_inflight_uri == current_uri) {
        return;
    }

    if (container->thumbnail_cancellable) {
        g_cancellable_cancel(container->thumbnail_cancellable);
        g_clear_object(&container->thumbnail_cancellable);
    }
    container->thumbnail_cancellable = g_cancellable_new();
    container->cpp_data.thumbnail_inflight_generation = container->cpp_data.thumbnail_generation;
    container->cpp_data.thumbnail_inflight_uri = current_uri;

    auto* ctx = new OverviewSnapshotCtx{};
    g_weak_ref_init(&ctx->container_weak, container);
    ctx->generation = container->cpp_data.thumbnail_generation;
    ctx->uri = current_uri;
    webkit_web_view_get_snapshot(
        wv,
        WEBKIT_SNAPSHOT_REGION_VISIBLE,
        WEBKIT_SNAPSHOT_OPTIONS_NONE,
        container->thumbnail_cancellable,
        on_overview_snapshot_ready,
        ctx
    );
#endif
}

static bool
should_manage_hyprland_offload()
{
    const char* hypr_sig = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!hypr_sig || hypr_sig[0] == '\0') {
        return false;
    }
    const char* force_offload = g_getenv("CIRRUS_FORCE_GRAPHICS_OFFLOAD");
    const bool force_on = force_offload &&
        (g_strcmp0(force_offload, "1") == 0 || g_ascii_strcasecmp(force_offload, "true") == 0);
    return !force_on;
}

void
orion_webview_tab_container_set_fullscreen_offload(
    OrionWebviewTabContainer* container,
    gboolean fullscreen)
{
    g_return_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container));
    if (!container->graphics_offload || !should_manage_hyprland_offload()) {
        return;
    }
    gtk_graphics_offload_set_enabled(
        container->graphics_offload,
        fullscreen != FALSE ? GTK_GRAPHICS_OFFLOAD_ENABLED : GTK_GRAPHICS_OFFLOAD_DISABLED);
}

static void
orion_webview_tab_container_init(OrionWebviewTabContainer* container)
{
    std::construct_at(&container->cpp_data);
    GWeakRef* ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(ref, NULL);
    container->previous_window_weak = ref;
    g_weak_ref_init(&container->tab_page_ref, NULL);
    g_weak_ref_init(&container->suspended_watched_content_ref, NULL);
    container->suspended_notify_handler_id = 0;
    container->overview_thumbnail = NULL;
    container->thumbnail_cancellable = NULL;
    container->thumbnail_prewarm_timer_id = 0;
    container->overview_mode = FALSE;

    GtkWidget* graphics_offload = gtk_graphics_offload_new(NULL);
    container->graphics_offload = GTK_GRAPHICS_OFFLOAD(graphics_offload);
    // On Hyprland, GtkGraphicsOffload promotes WebKit DMABuf surfaces into a child
    // wl_subsurface positioned below the toolbar. Hyprland applies the window's
    // decoration:rounding to that subsurface's own top-left/top-right corners (leaving
    // black corner cutouts below the toolbar) and can show stale subsurface frames when
    // switching apps. Disable subsurface offload in windowed mode on Hyprland unless
    // explicitly forced, and dynamically re-enable it during fullscreen video scanout
    // via orion_webview_tab_container_set_fullscreen_offload().
    if (should_manage_hyprland_offload()) {
        gtk_graphics_offload_set_enabled(container->graphics_offload, GTK_GRAPHICS_OFFLOAD_DISABLED);
    }
    gtk_widget_set_parent(graphics_offload, GTK_WIDGET(container));
}

static void
orion_webview_tab_container_dispose(GObject* object)
{
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(object);
    disconnect_suspended_content_watcher(container);
    g_weak_ref_clear(&container->suspended_watched_content_ref);
    orion_webview_tab_container_cancel_scheduled_thumbnail_capture(container);
    if (container->thumbnail_cancellable) {
        g_cancellable_cancel(container->thumbnail_cancellable);
        g_clear_object(&container->thumbnail_cancellable);
    }
    g_clear_object(&container->overview_thumbnail);
    g_weak_ref_clear(&container->tab_page_ref);
    g_clear_object(&container->preview_texture);
    if(container->previous_window_weak)
    {
        g_weak_ref_clear(container->previous_window_weak);
        g_clear_pointer(&container->previous_window_weak, g_free);
    }
    GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(container));
    while(GTK_IS_WIDGET(child))
    {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_widget_unparent(child);
        child = next;
    }
    G_OBJECT_CLASS(orion_webview_tab_container_parent_class)->dispose(object);
}

static void
orion_webview_tab_container_finalize(GObject* object)
{
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(object);
    std::destroy_at(&container->cpp_data);
    G_OBJECT_CLASS(orion_webview_tab_container_parent_class)->finalize(object);
}

static void
orion_webview_tab_container_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(widget);

    // When Tab Overview is open, render the captured webpage snapshot directly (bypassing
    // GtkGraphicsOffload so Libadwaita's AdwTabOverview zoom transitions never show blank cards).
    if (container->overview_mode && container->overview_thumbnail) {
        const float w = static_cast<float>(gtk_widget_get_width(widget));
        const float h = static_cast<float>(gtk_widget_get_height(widget));
        const float tw = static_cast<float>(gdk_texture_get_width(container->overview_thumbnail));
        const float th = static_cast<float>(gdk_texture_get_height(container->overview_thumbnail));
        if (w > 1.0f && h > 1.0f && tw > 1.0f && th > 1.0f) {
            const float scale = std::max(w / tw, h / th);
            const float draw_w = tw * scale;
            const float draw_h = th * scale;
            const float draw_x = (w - draw_w) * 0.5f;
            const graphene_rect_t clip = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
            const graphene_rect_t bounds = GRAPHENE_RECT_INIT(draw_x, 0.0f, draw_w, draw_h);
            gtk_snapshot_push_clip(snapshot, &clip);
            gtk_snapshot_append_scaled_texture(
                snapshot, container->overview_thumbnail, GSK_SCALING_FILTER_LINEAR, &bounds);
            gtk_snapshot_pop(snapshot);
            return;
        }
    }

    GtkWidget* content = gtk_graphics_offload_get_child(container->graphics_offload);
    if(content)
    {
        gtk_widget_snapshot_child(widget, GTK_WIDGET(container->graphics_offload), snapshot);
        g_clear_object(&container->preview_texture);
    }
    else 
    {
        GdkTexture* tex = container->overview_thumbnail ? container->overview_thumbnail : container->preview_texture;
        if(tex)
        {
            float width = (float)gtk_widget_get_width(widget);
            float height = (float)gtk_widget_get_height(widget);

            graphene_rect_t bounds = {.origin = {.x = 0, .y = 0}, .size = {.width = width, .height = height}};

            gtk_snapshot_append_scaled_texture(snapshot, tex, GSK_SCALING_FILTER_LINEAR, &bounds);
        }
    }
}

static void
orion_webview_tab_container_grab_content(OrionWebviewTabContainer* container)
{
    OrionApp* app = ORION_APP(g_application_get_default());
    OrionWebviewTabContent* content = orion_app_get_shared_tab(app, container->cpp_data.tab_id);
    if (content)
    {
        orion_webview_tab_container_set_child_content(container, content);
    }
}

OrionWebviewTabContent*
orion_webview_tab_container_ensure_content_attached(OrionWebviewTabContainer* container)
{
    g_return_val_if_fail(ORION_IS_WEBVIEW_TAB_CONTAINER(container), NULL);
    GtkWidget* child = gtk_graphics_offload_get_child(container->graphics_offload);
    if (child && ORION_IS_WEBVIEW_TAB_CONTENT(child))
    {
        return ORION_WEBVIEW_TAB_CONTENT(child);
    }
    orion_webview_tab_container_grab_content(container);
    return orion_webview_tab_container_get_content(container);
}

static void
orion_webview_tab_container_attach_if_unowned_or_active(OrionWebviewTabContainer* container)
{
    if (gtk_graphics_offload_get_child(container->graphics_offload) != NULL)
    {
        return;
    }
    OrionApp* app = ORION_APP(g_application_get_default());
    if (!app) return;
    OrionWebviewTabContent* content = orion_app_get_shared_tab(app, container->cpp_data.tab_id);
    if (!content) return;

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(container));
    const bool window_is_active = root && GTK_IS_WINDOW(root) && gtk_window_is_active(GTK_WINDOW(root));
    const bool content_is_unparented = gtk_widget_get_parent(GTK_WIDGET(content)) == NULL;
    if (content_is_unparented || window_is_active)
    {
        orion_webview_tab_container_set_child_content(container, content);
    }
}

static void
orion_webview_tab_container_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_webview_tab_container_parent_class)->map(widget);
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(widget);
    orion_webview_tab_container_attach_if_unowned_or_active(container);
}

static void
on_window_notify_is_active(GtkWindow* self, GParamSpec* pspec, OrionWebviewTabContainer* container)
{
    if(gtk_window_is_active(self))
    {
        orion_webview_tab_container_grab_content(container);
    }
}

static void
orion_webview_tab_container_root(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_webview_tab_container_parent_class)->root(widget);
    OrionWebviewTabContainer* container = ORION_WEBVIEW_TAB_CONTAINER(widget);
    GtkRoot* root = gtk_widget_get_root(widget);
    GtkWindow* win = (root && GTK_IS_WINDOW(root)) ? GTK_WINDOW(root) : NULL;
    if(win)
    {
        gpointer prev = g_weak_ref_get(container->previous_window_weak);
        if(prev)
        {
            defer([prev]{ g_object_unref(prev); });
            GtkWindow* prev_win = GTK_WINDOW(prev);
            g_signal_handlers_disconnect_by_data(prev_win, widget);
        }
        g_signal_connect_object(win, "notify::is-active", G_CALLBACK(on_window_notify_is_active), container, G_CONNECT_DEFAULT);
        g_weak_ref_set(container->previous_window_weak, win);
        orion_webview_tab_container_attach_if_unowned_or_active(container);
    }
}

void
orion_webview_tab_container_set_content_seq_num(OrionWebviewTabContainer* container, double seq_num, UpdateBackend update_backend)
{

    if(container->seq_num != seq_num)
    {
        container->seq_num = seq_num;
        if(update_backend == UpdateBackend::yes)
        {
            orion::UpdateTabQuery query{};
            query.id = container->cpp_data.tab_id;
            query.update_seq_num = true;
            query.seq_num = seq_num;
            global_core_api->update_tab(query, [](orion::Error err){ VERIFY_LOG(err); });
        }
        g_object_notify_by_pspec(G_OBJECT(container), obj_properties[PROP_SEQ_NUM]);
    }
}

void
orion_webview_tab_container_set_parent_id(OrionWebviewTabContainer* container, orion::TabId parent_id)
{
    if (parent_id == container->cpp_data.parent_id) return;
    
    container->cpp_data.parent_id = parent_id;
    g_object_notify_by_pspec(G_OBJECT(container), obj_properties[PROP_PARENT_ID]);
}

void 
orion_webview_tab_container_set_nested_tabs_expandable(OrionWebviewTabContainer* container, bool expandable)
{
    if(!!(expandable) != !!container->nested_tabs_expandable)
    {
        container->nested_tabs_expandable = expandable;

        g_object_notify_by_pspec(G_OBJECT(container), obj_properties[PROP_NESTED_TABS_EXPANDABLE]);
    }
}

bool
orion_webview_tab_container_set_group_expanded(OrionWebviewTabContainer* container, bool group_expanded)
{
    if(group_expanded != container->group_expanded)
    {
        container->group_expanded = group_expanded;
        
        orion::UpdateTabQuery query{};
        query.id = container->cpp_data.tab_id;
        query.is_collapsed = !group_expanded;
        query.update_is_collapsed = true;
        
        global_core_api->update_tab(query, [](orion::Error err){
            VERIFY_LOG(err);
        });
        return true;
    }
    else
    {
        return false;
    }
}

void
orion_webview_tab_container_set_indent(OrionWebviewTabContainer* container, int indent)
{
    if(indent != container->indent)
    {
        container->indent = indent;

        g_object_notify_by_pspec(G_OBJECT(container), obj_properties[PROP_INDENT]);
    } 
}

void
orion_webview_tab_container_set_content_is_suspended(OrionWebviewTabContainer* container, bool is_suspended)
{
    if (is_suspended)
    {
        clear_container_thumbnails(container);
    }
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        orion_webview_tab_content_set_is_suspended(content, is_suspended);
    }
}

void
orion_webview_tab_container_move_to_window(OrionWebviewTabContainer* container, orion::WindowId id, orion::TabId tab_after, orion::TabId parent_id, bool transfer_with_children)
{
    orion::MoveTabQuery query{};
    query.tab_id = container->cpp_data.tab_id;
    
    query.target_window_id = id;
    query.parent_tab_id = parent_id;
    query.is_nested_tabs_operation = transfer_with_children;
    query.after_tab_id = tab_after;
    // TODO: Set query.reorder_descendants = true if seq_num change originated from
    // sidebar, Vertical Tabs mode is active, and Show Nested Tabs setting is enabled.
    // Otherwise, set query.move_children_to_parent = true to fix parent tab hierarchy.
    global_core_api->move_tab(query, [](orion::Error err){
        VERIFY_LOG(err);
    });
}

void
orion_webview_tab_container_set_last_active_time(
    OrionWebviewTabContainer* container, orion::UnixTimeUtc64 last_active_time)
{
    orion::log_verbose(
        "orion_webview_tab_container_set_last_active_time: tab_id=%lld last_active_time=%lld",
        container->cpp_data.tab_id.value, last_active_time.value
    );
    container->cpp_data.last_active_time = last_active_time;
}

orion::UnixTimeUtc64
orion_webview_tab_container_get_last_active_time(OrionWebviewTabContainer* container)
{
    return container->cpp_data.last_active_time;
}

static void
orion_webview_tab_container_set_property(GObject* object, guint property_id, const GValue* value, GParamSpec* pspec)
{
    orion::log_verbose("orion_webview_tab_container_set_property: property_id=%u", property_id);
    OrionWebviewTabContainer* self = ORION_WEBVIEW_TAB_CONTAINER(object);

    switch (property_id)
    {
        //NOTE: these are only here to emit property changed signals based on the tab content for this tab
        case PROP_ID:
            self->cpp_data.tab_id = orion::TabId(g_value_get_int64(value));
            break;
        case PROP_PARENT_ID:
            orion_webview_tab_container_set_parent_id(self, orion::TabId(g_value_get_int64(value)));
            break;
        case PROP_NESTED_TABS_EXPANDABLE:
            orion_webview_tab_container_set_nested_tabs_expandable(self, g_value_get_boolean(value));
            break;
        case PROP_INDENT:
            orion_webview_tab_container_set_indent(self, g_value_get_int(value));
            break;
        case PROP_URI:
        {
            const char* uri = g_value_get_string(value);
            const std::string next_uri = uri ? uri : "";
            if (next_uri != self->cpp_data.last_known_uri) {
                self->cpp_data.last_known_uri = next_uri;
                self->cpp_data.thumbnail_generation++;
            }
            break;
        }
        case PROP_ICON:
            break;
        case PROP_IS_LOADING:
        {
            const bool loading = g_value_get_boolean(value) != FALSE;
            if (loading != self->cpp_data.last_known_is_loading) {
                self->cpp_data.last_known_is_loading = loading;
                self->cpp_data.thumbnail_generation++;
            }
            break;
        }
        case PROP_TAB_TITLE:
            break;
        case PROP_CAN_GO_BACK:
            break;
        case PROP_CAN_GO_FORWARD:
            break;
        case PROP_SEQ_NUM:
            self->seq_num = g_value_get_double(value);
            break;
        case PROP_IS_READERABLE:
            break;
        case PROP_READER_MODE_ENABLED:
        {
            const bool reader_mode = g_value_get_boolean(value) != FALSE;
            if (reader_mode != self->cpp_data.last_known_reader_mode_enabled) {
                self->cpp_data.last_known_reader_mode_enabled = reader_mode;
                self->cpp_data.thumbnail_generation++;
            }
            break;
        }
        case PROP_IS_PLAYING_AUDIO:
            break;
        case PROP_IS_MUTED:
            break;
        case PROP_IS_CAPTURING_CAMERA:
            break;
        case PROP_IS_CAPTURING_MICROPHONE:
            break;
        case PROP_IS_CAPTURING_DISPLAY:
            break;
        case PROP_IS_CAPTURING_MEDIA:
            break;
        case PROP_TLS_STATUS:
            break;
        case PROP_BACK_LIST:
            break;
        case PROP_FORWARD_LIST:
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
            break;
    }
}

orion::TabId
orion_webview_tab_container_get_id(OrionWebviewTabContainer* container)
{
    return container->cpp_data.tab_id;
}

orion::TabId
orion_webview_tab_container_get_parent_id(OrionWebviewTabContainer* container)
{
    return container->cpp_data.parent_id;
}

std::string
orion_webview_tab_container_get_title(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_title(content);
    }
    else
    {
        return "";
    }
}

GIcon*
orion_webview_tab_container_get_icon(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_icon(content);
    }
    else
    {
        return NULL;
    }
}

bool
orion_webview_tab_container_get_is_loading(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_is_loading(content);
    }
    else
    {
        return false;
    }
}

gboolean
orion_webview_tab_container_get_is_playing_audio(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_is_playing_audio(content) : FALSE;
}

gboolean
orion_webview_tab_container_get_is_muted(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_is_muted(content) : FALSE;
}

gboolean
orion_webview_tab_container_get_is_capturing_camera(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_is_capturing_camera(content) : FALSE;
}

gboolean
orion_webview_tab_container_get_is_capturing_microphone(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_is_capturing_microphone(content) : FALSE;
}

gboolean
orion_webview_tab_container_get_is_capturing_display(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_is_capturing_display(content) : FALSE;
}

gboolean
orion_webview_tab_container_get_is_capturing_media(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_is_capturing_media(content) : FALSE;
}

orion::TlsStatus
orion_webview_tab_container_get_tls_status(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_tls_status(content) : orion::TlsStatus::none;
}

orion::BackForwardList*
orion_webview_tab_container_get_back_list(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_back_list(content) : NULL;
}

orion::BackForwardList*
orion_webview_tab_container_get_forward_list(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    return content ? orion_webview_tab_content_get_forward_list(content) : NULL;
}

void
orion_webview_tab_container_set_is_muted(OrionWebviewTabContainer* container, gboolean muted)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content) orion_webview_tab_content_set_is_muted(content, muted);
}

bool
orion_webview_tab_container_get_is_suspended(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_is_suspended(content);
    }
    else
    {
        return false;
    }
}

double
orion_webview_tab_container_get_seq_num(OrionWebviewTabContainer* container)
{
    return container->seq_num;
}

bool
orion_webview_tab_container_get_nested_tabs_expandable(OrionWebviewTabContainer* container)
{
    return container->nested_tabs_expandable;
}

int
orion_webview_tab_container_get_indent(OrionWebviewTabContainer* container)
{
    return container->indent;
}

orion::Uri
orion_webview_tab_container_get_uri(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_uri(content);
    }
    else
    {
        return orion::Uri::parse_strict("");
    }
}

bool
orion_webview_tab_container_get_can_go_back(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_can_go_back(content);
    }
    else
    {
        return false;
    }
}

bool
orion_webview_tab_container_get_can_go_forward(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_can_go_forward(content);
    }
    else
    {
        return false;
    }
}

bool
orion_webview_tab_container_get_group_expanded(OrionWebviewTabContainer* container)
{
    return container->group_expanded;
}

bool
orion_webview_tab_container_get_is_readerable(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_is_readerable(content);
    }
    else
    {
        return false;
    }
}

bool
orion_webview_tab_container_get_reader_mode_enabled(OrionWebviewTabContainer* container)
{
    OrionWebviewTabContent* content = orion_webview_tab_container_get_content(container);
    if(content)
    {
        return orion_webview_tab_content_get_reader_mode_enabled(content);
    }
    else
    {
        return false;
    }
}


static void
orion_webview_tab_container_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionWebviewTabContainer* self = ORION_WEBVIEW_TAB_CONTAINER(object);

    switch (prop_id)
    {
        case PROP_ID:
            g_value_set_int64(value, orion_webview_tab_container_get_id(self).value);
            break;
        case PROP_PARENT_ID:
            g_value_set_int64(value, orion_webview_tab_container_get_parent_id(self).value);
            break;
        case PROP_TAB_TITLE:
            g_value_set_string(value, orion_webview_tab_container_get_title(self).c_str());
            break;
        case PROP_ICON:
            g_value_take_object(value, orion_webview_tab_container_get_icon(self));
            break;
        case PROP_IS_LOADING:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_loading(self));
            break;
        case PROP_SEQ_NUM:
            g_value_set_double(value, orion_webview_tab_container_get_seq_num(self));
            break;
        case PROP_NESTED_TABS_EXPANDABLE:
            g_value_set_boolean(value, orion_webview_tab_container_get_nested_tabs_expandable(self));
            break;
        case PROP_INDENT:
            g_value_set_int(value, orion_webview_tab_container_get_indent(self));
            break;
        case PROP_URI:
            g_value_set_string(value, orion_webview_tab_container_get_uri(self).uri().c_str());
            break;
        case PROP_CAN_GO_BACK:
            g_value_set_boolean(value, orion_webview_tab_container_get_can_go_back(self));
            break;
        case PROP_CAN_GO_FORWARD:
            g_value_set_boolean(value, orion_webview_tab_container_get_can_go_forward(self));
            break;
        case PROP_IS_READERABLE:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_readerable(self));
            break;
        case PROP_READER_MODE_ENABLED:
            g_value_set_boolean(value, orion_webview_tab_container_get_reader_mode_enabled(self));
            break;
        case PROP_IS_PLAYING_AUDIO:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_playing_audio(self));
            break;
        case PROP_IS_MUTED:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_muted(self));
            break;
        case PROP_IS_CAPTURING_CAMERA:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_capturing_camera(self));
            break;
        case PROP_IS_CAPTURING_MICROPHONE:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_capturing_microphone(self));
            break;
        case PROP_IS_CAPTURING_DISPLAY:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_capturing_display(self));
            break;
        case PROP_IS_CAPTURING_MEDIA:
            g_value_set_boolean(value, orion_webview_tab_container_get_is_capturing_media(self));
            break;
        case PROP_TLS_STATUS:
            g_value_set_int64(value, static_cast<gint64>(static_cast<int64_t>(orion_webview_tab_container_get_tls_status(self))));
            break;
        case PROP_BACK_LIST:
            g_value_take_boxed(value, orion_webview_tab_container_get_back_list(self));
            break;
        case PROP_FORWARD_LIST:
            g_value_take_boxed(value, orion_webview_tab_container_get_forward_list(self));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_webview_tab_container_class_init(OrionWebviewTabContainerClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = orion_webview_tab_container_dispose;
    object_class->finalize = orion_webview_tab_container_finalize;
    object_class->set_property = orion_webview_tab_container_set_property;
    object_class->get_property = orion_webview_tab_container_get_property;

    obj_properties[PROP_ID] = g_param_spec_int64(
        "id", NULL, NULL, INT64_MIN, INT64_MAX, 0, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_PARENT_ID] = g_param_spec_int64(
        "parent-id", NULL, NULL, INT64_MIN, INT64_MAX, 0, GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_TAB_TITLE] = g_param_spec_string(
        "tab-title", NULL, NULL, "", GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_ICON] = g_param_spec_object(
        "icon", NULL, NULL, G_TYPE_ICON, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_LOADING] = g_param_spec_boolean(
        "is-loading", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    //NOTE: construct only to enforce mindfulness about backend updates when setting this later
    obj_properties[PROP_SEQ_NUM] = g_param_spec_double(
        "seq-num", NULL, NULL, -DBL_MAX, DBL_MAX, 0, GParamFlags(G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_NESTED_TABS_EXPANDABLE] = g_param_spec_boolean(
        "nested-tabs-expandable", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_INDENT] = g_param_spec_int(
        "indent", NULL, NULL, 0, INT_MAX, 0, GParamFlags(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_URI] = g_param_spec_string(
        "uri", NULL, NULL, "", GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_CAN_GO_BACK] = g_param_spec_boolean(
        "can-go-back", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_CAN_GO_FORWARD] = g_param_spec_boolean(
        "can-go-forward", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_READERABLE] = g_param_spec_boolean(
        "is-readerable", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_READER_MODE_ENABLED] = g_param_spec_boolean(
        "reader-mode-enabled", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_PLAYING_AUDIO] = g_param_spec_boolean(
        "is-playing-audio", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_MUTED] = g_param_spec_boolean(
        "is-muted", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_CAMERA] = g_param_spec_boolean(
        "is-capturing-camera", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_MICROPHONE] = g_param_spec_boolean(
        "is-capturing-microphone", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_DISPLAY] = g_param_spec_boolean(
        "is-capturing-display", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_IS_CAPTURING_MEDIA] = g_param_spec_boolean(
        "is-capturing-media", NULL, NULL, false, GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_TLS_STATUS] = g_param_spec_int64("tls-status", NULL, NULL, INT64_MIN, INT64_MAX, gint64(orion::TlsStatus::none),
        GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_BACK_LIST] = g_param_spec_boxed("back-list", NULL, NULL, APP_TYPE_BACK_FORWARD_LIST,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    obj_properties[PROP_FORWARD_LIST] = g_param_spec_boxed("forward-list", NULL, NULL, APP_TYPE_BACK_FORWARD_LIST,
        GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, N_PROPS, obj_properties);

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->snapshot = orion_webview_tab_container_snapshot;
    widget_class->map = orion_webview_tab_container_map;
    widget_class->root = orion_webview_tab_container_root;

    gtk_widget_class_set_layout_manager_type(widget_class, GTK_TYPE_BIN_LAYOUT);
}