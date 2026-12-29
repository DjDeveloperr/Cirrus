#define ENABLE_VERBOSE_LOGS 0

#include <atomic>
#include <memory>
#include <string>

#include <glib/gi18n.h>

#include "js_sidebar.h"

#include "window/main_window/main_window.h"

namespace { // always wrap CppWrapper struct into anonymous namespace to avoid nasty ODR violations

struct CppWrapper {
    std::string active_extension_id;
};

}

struct _JsSidebar {
    GtkBox parent;

    GtkLabel* title_label;

    GtkStack* content_stack;
    GtkTextView* text_view;
    GtkBox* extension_panel_box;

    int32_t epoch;

    CppWrapper cpp_wrapper;
};

G_DEFINE_TYPE(JsSidebar, js_sidebar, GTK_TYPE_BOX)

static void
clear_extension_panel_box(JsSidebar* self, GtkWidget* keep_widget)
{
    if (!self->extension_panel_box) {
        return;
    }

    GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self->extension_panel_box));
    while (child != nullptr) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        if (child != keep_widget) {
            gtk_box_remove(self->extension_panel_box, child);
        }
        child = next;
    }
}

static void
js_sidebar_dispose(GObject* gobject)
{
    JsSidebar* self = APP_JS_SIDEBAR(gobject);
    clear_extension_panel_box(self, nullptr);
    G_OBJECT_CLASS(js_sidebar_parent_class)->dispose(gobject);
}

static void
js_sidebar_finalize(GObject* gobject)
{
    JsSidebar* self = APP_JS_SIDEBAR(gobject);
    std::destroy_at(&self->cpp_wrapper);
    G_OBJECT_CLASS(js_sidebar_parent_class)->finalize(gobject);
}

static void
js_sidebar_init(JsSidebar* self)
{
    std::construct_at(&self->cpp_wrapper);
    gtk_widget_init_template(GTK_WIDGET(self));
}

int32_t
js_sidebar_start_operation(JsSidebar* self, const char* title)
{
    gtk_label_set_label(self->title_label, title ? title : "");
    gtk_stack_set_visible_child_name(self->content_stack, "text");

    static std::atomic<int32_t> global_programmable_button_epoch{1}; //has to be different from default value inside the js sidebar struct

    self->epoch = global_programmable_button_epoch.fetch_add(1, std::memory_order_relaxed);

    return self->epoch;
}

void
js_sidebar_clear(JsSidebar* self, int32_t epoch)
{
    GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->text_view);

    const char* empty = "";
    gtk_text_buffer_set_text(buffer, empty, 0);
}

void
js_sidebar_set_content(JsSidebar* self, int32_t epoch, std::string_view content)
{
    if (g_utf8_validate(content.data(), static_cast<gssize>(content.length()), nullptr)) {
        GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->text_view);

        gtk_text_buffer_set_text(buffer, content.data(), static_cast<int>(content.length()));
    }
}

void
js_sidebar_add_content(JsSidebar* self, int32_t epoch, std::string_view content)
{
    if (g_utf8_validate(content.data(), static_cast<gssize>(content.length()), nullptr)) {
        GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->text_view);

        GtkTextIter end_iter = {};

        gtk_text_buffer_get_end_iter(buffer, &end_iter);

        gtk_text_buffer_insert(buffer, &end_iter, content.data(), static_cast<int>(content.length()));
    }
}

char*
js_sidebar_get_content(JsSidebar* self)
{
    GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->text_view);
    GtkTextIter start = {}, end = {};
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    return gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
}

bool
js_sidebar_match_epoch(JsSidebar* self, int32_t epoch)
{
    return self->epoch == epoch;
}

void
js_sidebar_show_extension_panel(
    JsSidebar* self,
    const char* extension_id,
    const char* title,
    GtkWidget* webview)
{
    g_return_if_fail(APP_IS_JS_SIDEBAR(self));

    self->cpp_wrapper.active_extension_id = extension_id ? extension_id : "";
    gtk_label_set_label(
        self->title_label,
        (title && title[0] != '\0') ? title : _("Extension"));

    clear_extension_panel_box(self, webview);

    if (webview != nullptr) {
        g_object_ref_sink(webview);

        GtkWidget* current_parent = gtk_widget_get_parent(webview);
        if (current_parent != GTK_WIDGET(self->extension_panel_box)) {
            if (current_parent != nullptr) {
                if (GTK_IS_BOX(current_parent)) {
                    gtk_box_remove(GTK_BOX(current_parent), webview);
                } else {
                    gtk_widget_unparent(webview);
                }
            }
            gtk_widget_set_hexpand(webview, TRUE);
            gtk_widget_set_vexpand(webview, TRUE);
            gtk_box_append(self->extension_panel_box, webview);
        } else {
            gtk_widget_set_hexpand(webview, TRUE);
            gtk_widget_set_vexpand(webview, TRUE);
        }

        g_object_unref(webview);
    }

    gtk_stack_set_visible_child_name(self->content_stack, "extension");
}

void
js_sidebar_clear_extension_panel(JsSidebar* self, const char* extension_id_or_null)
{
    g_return_if_fail(APP_IS_JS_SIDEBAR(self));

    if (extension_id_or_null != nullptr &&
        self->cpp_wrapper.active_extension_id != extension_id_or_null) {
        return;
    }

    clear_extension_panel_box(self, nullptr);
    self->cpp_wrapper.active_extension_id.clear();
}

const char*
js_sidebar_get_active_extension_id(JsSidebar* self)
{
    g_return_val_if_fail(APP_IS_JS_SIDEBAR(self), nullptr);

    if (self->cpp_wrapper.active_extension_id.empty()) {
        return nullptr;
    }
    return self->cpp_wrapper.active_extension_id.c_str();
}

static void
on_close_clicked(GtkButton* button, JsSidebar* self)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!MAIN_IS_WINDOW(root)) {
        return;
    }
    MainWindow* win = MAIN_WINDOW(root);

    AdwOverlaySplitView* view = main_window_get_js_sidebar_split_view(win);
    adw_overlay_split_view_set_show_sidebar(view, false);
}

static void
js_sidebar_class_init(JsSidebarClass* klass)
{
    G_OBJECT_CLASS(klass)->dispose = js_sidebar_dispose;
    G_OBJECT_CLASS(klass)->finalize = js_sidebar_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/main_window/js_sidebar/js_sidebar.ui");
    gtk_widget_class_bind_template_child(widget_class, JsSidebar, title_label);
    gtk_widget_class_bind_template_child(widget_class, JsSidebar, content_stack);
    gtk_widget_class_bind_template_child(widget_class, JsSidebar, text_view);
    gtk_widget_class_bind_template_child(widget_class, JsSidebar, extension_panel_box);
    gtk_widget_class_bind_template_callback(widget_class, on_close_clicked);
}
