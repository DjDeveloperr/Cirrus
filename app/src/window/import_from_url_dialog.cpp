#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "import_from_url_dialog.h"

struct _ImportFromUrlDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* url_card_host;
    GtkBox* url_card_content;
    GtkBox* footer_box;

    GtkEntry* entry;
};

G_DEFINE_TYPE(ImportFromUrlDialog, import_from_url_dialog, ADW_TYPE_DIALOG)

enum {
    SIG_FINISHED,
    N_SIGNALS,
};

static guint signals[N_SIGNALS] = {};

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child, int pad_v, int pad_h)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), pad_v, pad_h, pad_v, pad_h);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
on_dialog_map(GtkWidget* widget, gpointer)
{
    ImportFromUrlDialog* self = APP_IMPORT_FROM_URL_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
import_from_url_dialog_new()
{
    return ADW_DIALOG(g_object_new(APP_TYPE_IMPORT_FROM_URL_DIALOG, NULL));
}

static void
on_cancel_button_clicked(CirrusButton*, gpointer user_data)
{
    g_signal_emit(user_data, signals[SIG_FINISHED], 0, NULL);
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
submit_import(ImportFromUrlDialog* dialog)
{
    g_signal_emit(dialog, signals[SIG_FINISHED], 0, gtk_editable_get_text(GTK_EDITABLE(dialog->entry)));
    adw_dialog_close(ADW_DIALOG(dialog));
}

static void
on_import_button_clicked(CirrusButton*, gpointer user_data)
{
    submit_import(APP_IMPORT_FROM_URL_DIALOG(user_data));
}

static void
on_entry_activate(GtkEntry*, gpointer user_data)
{
    submit_import(APP_IMPORT_FROM_URL_DIALOG(user_data));
}

static void
import_from_url_dialog_init(ImportFromUrlDialog* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->url_card_host, GTK_WIDGET(win->url_card_content), 12, 14);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_button_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* import_btn = cirrus_button_new(_("Import"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(import_btn, 96, -1);
    g_signal_connect(import_btn, "clicked", G_CALLBACK(on_import_button_clicked), win);
    gtk_box_append(win->footer_box, import_btn);

    g_signal_connect(win->entry, "activate", G_CALLBACK(on_entry_activate), win);

    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Import from URL"), body, 500, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    g_signal_connect(win, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
import_from_url_dialog_class_init(ImportFromUrlDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/import_from_url_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ImportFromUrlDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ImportFromUrlDialog, url_card_host);
    gtk_widget_class_bind_template_child(widget_class, ImportFromUrlDialog, url_card_content);
    gtk_widget_class_bind_template_child(widget_class, ImportFromUrlDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, ImportFromUrlDialog, entry);

    signals[SIG_FINISHED] = g_signal_new("finished", APP_TYPE_IMPORT_FROM_URL_DIALOG, G_SIGNAL_RUN_FIRST, 0, NULL, NULL,
        g_cclosure_marshal_VOID__STRING, G_TYPE_NONE, 1, G_TYPE_STRING, NULL);
}
