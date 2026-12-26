#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <memory>
#include <string>

#include <common/src/log.h>
#include <common/src/defer.h>
#include <util/text_util.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "delete_csv_passwords_dialog.h"

struct _DeleteCsvPasswordsDialog
{
    AdwDialog parent;

    uint n_imported;
    std::string csv_file_path;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* info_card_host;
    GtkBox* info_card_content;
    GtkBox* footer_box;

    GtkLabel* title_label;
    CirrusButton* delete_file_button;
};

G_DEFINE_TYPE(DeleteCsvPasswordsDialog, delete_csv_passwords_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 12, 14, 12, 14);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
set_title_label(DeleteCsvPasswordsDialog* self)
{
    // This translation approach will probably not work well for some languages and
    // may need to be revisited in the future
    std::string s = orion::text::ngettext_string(
        "%1$u password",
        "%1$u passwords",
        self->n_imported
    );

    gchar* filename = g_path_get_basename(self->csv_file_path.c_str());
    defer([filename]{ g_free(filename); });

    std::string title = orion::text::translatef(
        "Cirrus successfully imported %1$s. Do you want to delete ‘%2$s’?",
        s.c_str(), filename
    );
    gtk_label_set_text(self->title_label, title.c_str());
}

static void
set_delete_file_label(DeleteCsvPasswordsDialog* self)
{
    gchar* filename = g_path_get_basename(self->csv_file_path.c_str());
    defer([filename]{ g_free(filename); });

    std::string filename_str;

    if (filename) {
        filename_str = filename;
    }

    std::string label = "Delete ‘" + filename_str + "’";
    cirrus_button_set_label(self->delete_file_button, label.c_str());
}

AdwDialog*
delete_csv_passwords_dialog_new()
{
    return ADW_DIALOG(g_object_new(DELETE_CSV_PASSWORDS_DIALOG_TYPE, NULL));
}

AdwDialog*
delete_csv_passwords_dialog_new_for_import_result(
    uint n_imported, const char* csv_file_path)
{
    DeleteCsvPasswordsDialog* self = APP_DELETE_CSV_PASSWORDS_DIALOG(delete_csv_passwords_dialog_new());

    self->n_imported = n_imported;
    self->csv_file_path = csv_file_path;

    set_title_label(self);
    set_delete_file_label(self);

    return ADW_DIALOG(self);
}

static void
on_not_now_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
delete_file(DeleteCsvPasswordsDialog* self)
{
    GError* error = NULL;
    GFile* file = g_file_new_for_path(self->csv_file_path.c_str());
    defer([file]{ g_object_unref(file); });

    if (!g_file_delete(file, NULL, &error)) {
        defer([error]{ g_error_free(error); });
        orion::log_error("failed to delete file: %s", error->message);
        return;
    }

    orion::log_info("file deleted: %s", self->csv_file_path.c_str());
}

static void
on_delete_file_clicked(CirrusButton*, gpointer user_data)
{
    DeleteCsvPasswordsDialog* self = APP_DELETE_CSV_PASSWORDS_DIALOG(user_data);
    delete_file(self);
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
delete_csv_passwords_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(delete_csv_passwords_dialog_parent_class)->map(widget);
    DeleteCsvPasswordsDialog* self = APP_DELETE_CSV_PASSWORDS_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
delete_csv_passwords_dialog_finalize(GObject* object)
{
    DeleteCsvPasswordsDialog* self = APP_DELETE_CSV_PASSWORDS_DIALOG(object);

    std::destroy_at(&self->csv_file_path);

    G_OBJECT_CLASS(delete_csv_passwords_dialog_parent_class)->finalize(object);
}

static void
delete_csv_passwords_dialog_init(DeleteCsvPasswordsDialog* self)
{
    std::construct_at(&self->csv_file_path);

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->info_card_host, GTK_WIDGET(self->info_card_content));

    GtkWidget* delete_btn = cirrus_button_new(_("Delete File"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_hexpand(delete_btn, TRUE);
    g_signal_connect(delete_btn, "clicked", G_CALLBACK(on_delete_file_clicked), self);
    gtk_box_append(self->footer_box, delete_btn);
    self->delete_file_button = CIRRUS_BUTTON(delete_btn);

    GtkWidget* not_now_btn = cirrus_button_new(_("Not Now"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(not_now_btn, TRUE);
    g_signal_connect(not_now_btn, "clicked", G_CALLBACK(on_not_now_clicked), self);
    gtk_box_append(self->footer_box, not_now_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Delete Imported File"), body, 440, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
delete_csv_passwords_dialog_class_init(DeleteCsvPasswordsDialogClass* klass)
{
    G_OBJECT_CLASS(klass)->finalize = delete_csv_passwords_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = delete_csv_passwords_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/delete_csv_passwords_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, DeleteCsvPasswordsDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, DeleteCsvPasswordsDialog, info_card_host);
    gtk_widget_class_bind_template_child(widget_class, DeleteCsvPasswordsDialog, info_card_content);
    gtk_widget_class_bind_template_child(widget_class, DeleteCsvPasswordsDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, DeleteCsvPasswordsDialog, title_label);
}
