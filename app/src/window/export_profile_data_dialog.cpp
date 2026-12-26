#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include <memory>
#include <sstream>
#include <string>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "export_profile_data_dialog.h"
#include <core/sync/sync_service.h>

namespace
{
    struct ExportProfileDataDialogPrivate
    {
        std::string file_name;
        orion::ProfileId profile_id{};
        std::shared_ptr<orion::SyncService> sync_service;
        orion::SyncService::OperationHandle operation_handle;
        bool export_running = false;
        bool cancel_requested = false;
    };
}

struct _ExportProfileDataDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* log_card_host;
    GtkBox* log_card_content;
    GtkBox* footer_box;

    GtkTextView* log_text_view;
    CirrusButton* ok_button;
    CirrusButton* cancel_button;
    ExportProfileDataDialogPrivate private_data;
};

G_DEFINE_TYPE(ExportProfileDataDialog, export_profile_data_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child, int pad_v, int pad_h)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), pad_v, pad_h, pad_v, pad_h);
    gtk_widget_set_hexpand(card, TRUE);
    gtk_widget_set_vexpand(card, gtk_widget_get_vexpand(child));
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
on_dialog_map(GtkWidget* widget, gpointer)
{
    ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
append_log_line(ExportProfileDataDialog* self, const std::string& line)
{
    GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->log_text_view);
    GtkTextIter end_iter;
    gtk_text_buffer_get_end_iter(buffer, &end_iter);
    gtk_text_buffer_insert(buffer, &end_iter, line.c_str(), -1);
    gtk_text_buffer_insert(buffer, &end_iter, "\n", 1);

    g_idle_add_once([](gpointer data){
        ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(data);
        if (!gtk_widget_get_root(GTK_WIDGET(self))) {
            g_object_unref(self);
            return;
        }
        GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->log_text_view);
        GtkTextIter end_iter;
        gtk_text_buffer_get_end_iter(buffer, &end_iter);
        gtk_text_view_scroll_to_iter(self->log_text_view, &end_iter, 0.0, FALSE, 0.0, 1.0);
        g_object_unref(self);
    }, g_object_ref(self));
}

AdwDialog*
export_profile_data_dialog_new()
{
    return ADW_DIALOG(g_object_new(EXPORT_PROFILE_DATA_DIALOG_TYPE, NULL));
}

AdwDialog*
export_profile_data_dialog_new_for_file_name(const char* file_name, orion::ProfileId profile_id)
{
    ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(export_profile_data_dialog_new());
    self->private_data.file_name = file_name ? file_name : "";
    self->private_data.profile_id = profile_id;

    GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->log_text_view);
    gtk_text_buffer_set_text(buffer, "", -1);

    return ADW_DIALOG(self);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(user_data);
    if (self->private_data.export_running && self->private_data.sync_service) {
        if (!self->private_data.cancel_requested) {
            self->private_data.cancel_requested = true;
            append_log_line(self, "Status: Cancelling export...");
            if (self->private_data.operation_handle) {
                self->private_data.operation_handle->cancel();
            }
        }
        gtk_widget_set_sensitive(GTK_WIDGET(self->cancel_button), false);
        return;
    }
    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_ok_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
export_profile_data_dialog_finalize(GObject* object)
{
    ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(object);

    if (self->private_data.operation_handle) {
        self->private_data.operation_handle->cancel();
    }
    std::destroy_at(&self->private_data);

    G_OBJECT_CLASS(export_profile_data_dialog_parent_class)->finalize(object);
}

static void
export_to(ExportProfileDataDialog* self, orion::ProfileId profile_id, const std::string& directory, orion::SyncService::ProgressHandler progress_handler, orion::SyncService::ExportToCompletionHandler reply)
{
    if (!self->private_data.sync_service) {
        reply(MAKE_ERROR(orion::ErrorCode::invalid_state, "Sync service is not initialized"));
        return;
    }
    append_log_line(self, "Preparing profile export");
    append_log_line(self, std::string("Selected destination: ") + (directory.empty() ? "<unknown>" : directory));
    append_log_line(self, "Status: Waiting for export...");
    self->private_data.operation_handle = self->private_data.sync_service->export_to(profile_id, directory, progress_handler, reply);
    if (!self->private_data.operation_handle) {
        reply(MAKE_ERROR(orion::ErrorCode::invalid_state, "Failed to start export"));
        return;
    }
    if (self->private_data.cancel_requested) {
        self->private_data.operation_handle->cancel();
    }
}

static void
export_to_progress(ExportProfileDataDialog* self, int done, int total, const std::string& description)
{
    std::stringstream ss;
    ss << "[" << done << "/" << total << "] " << description;
    append_log_line(self, ss.str());
}

static detached_task
export_task(ExportProfileDataDialog* self)
{
    self->private_data.sync_service = global_core_api->make_sync_service();
    self->private_data.operation_handle.reset();
    self->private_data.export_running = true;
    self->private_data.cancel_requested = false;

    gtk_widget_set_sensitive(GTK_WIDGET(self->ok_button), false);
    gtk_widget_set_sensitive(GTK_WIDGET(self->cancel_button), true);
    orion::gtk::WeakRefWrapper weak_ref_self(self);
    auto progress_cb = [weak_ref_self](int done, int total, const std::string& description){
        auto ref_self = weak_ref_self.lock();
        if(!ref_self) {
            return;
        }
        ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(ref_self.get());
        export_to_progress(self, done, total, description);
    };
    orion::Error result = co_await async(
        export_to, self, self->private_data.profile_id, self->private_data.file_name, progress_cb
    );
    self->private_data.operation_handle.reset();
    self->private_data.export_running = false;
    if(result == orion::Error::ok()) {
        append_log_line(self, "Status: Export successful");
        gtk_widget_set_sensitive(GTK_WIDGET(self->ok_button), true);
        gtk_widget_set_sensitive(GTK_WIDGET(self->cancel_button), false);
    }
    else if (result.code() == orion::ErrorCode::cancelled) {
        append_log_line(self, "Status: Export cancelled");
        gtk_widget_set_sensitive(GTK_WIDGET(self->ok_button), true);
        gtk_widget_set_sensitive(GTK_WIDGET(self->cancel_button), false);
    }
    else {
        append_log_line(self, "Status: Export failed with: " + result.message());
        gtk_widget_set_sensitive(GTK_WIDGET(self->ok_button), true);
        gtk_widget_set_sensitive(GTK_WIDGET(self->cancel_button), false);
    }
}

static void
export_profile_data_dialog_attached(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(export_profile_data_dialog_parent_class)->root(widget);

    ExportProfileDataDialog* self = APP_EXPORT_PROFILE_DATA_DIALOG(widget);

    export_task(self);
}

static void
export_profile_data_dialog_detached(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(export_profile_data_dialog_parent_class)->unroot(widget);
}

static void
export_profile_data_dialog_init(ExportProfileDataDialog* self)
{
    std::construct_at(&self->private_data);

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->log_card_host, GTK_WIDGET(self->log_card_content), 8, 8);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);
    self->cancel_button = CIRRUS_BUTTON(cancel_btn);

    GtkWidget* ok_btn = cirrus_button_new(_("OK"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(ok_btn, 88, -1);
    gtk_widget_set_sensitive(ok_btn, FALSE);
    g_signal_connect(ok_btn, "clicked", G_CALLBACK(on_ok_clicked), self);
    gtk_box_append(self->footer_box, ok_btn);
    self->ok_button = CIRRUS_BUTTON(ok_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Export Profile Data"), body, 620, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
export_profile_data_dialog_class_init(ExportProfileDataDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = export_profile_data_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->root = export_profile_data_dialog_attached;
    widget_class->unroot = export_profile_data_dialog_detached;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/export_profile_data_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ExportProfileDataDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ExportProfileDataDialog, log_card_host);
    gtk_widget_class_bind_template_child(widget_class, ExportProfileDataDialog, log_card_content);
    gtk_widget_class_bind_template_child(widget_class, ExportProfileDataDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, ExportProfileDataDialog, log_text_view);
}
