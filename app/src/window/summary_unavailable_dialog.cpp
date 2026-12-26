#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "summary_unavailable_dialog.h"
#include "settings_dialog.h"
#include "window/main_window/main_window.h"

struct _SummaryUnavailableDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(SummaryUnavailableDialog, summary_unavailable_dialog, ADW_TYPE_DIALOG)

AdwDialog*
summary_unavailable_dialog_new()
{
    return ADW_DIALOG(g_object_new(SUMMARY_UNAVAILABLE_DIALOG_TYPE, NULL));
}

static void
on_open_settings_clicked(CirrusButton*, gpointer user_data)
{
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(user_data)));
    adw_dialog_close(ADW_DIALOG(user_data));
    settings_dialog_present(win, 7);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
summary_unavailable_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(summary_unavailable_dialog_parent_class)->map(widget);
    SummaryUnavailableDialog* self = SUMMARY_UNAVAILABLE_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
summary_unavailable_dialog_init(SummaryUnavailableDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* open_settings_btn = cirrus_button_new(_("Open Settings…"), CK_BUTTON_PRIMARY);
    gtk_widget_set_hexpand(open_settings_btn, TRUE);
    g_signal_connect(open_settings_btn, "clicked", G_CALLBACK(on_open_settings_clicked), self);
    gtk_box_append(self->footer_box, open_settings_btn);

    GtkWidget* remove_item_btn = cirrus_button_new(_("Remove item from the menu"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(remove_item_btn, TRUE);
    g_signal_connect(remove_item_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, remove_item_btn);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(cancel_btn, TRUE);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Summary Unavailable"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
summary_unavailable_dialog_class_init(SummaryUnavailableDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = summary_unavailable_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/summary_unavailable_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, SummaryUnavailableDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, SummaryUnavailableDialog, footer_box);
}
