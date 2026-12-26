#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "updating_orion_dialog.h"
#include "up_to_date_dialog.h"
#include "util/dialog_util.h"

struct _UpdatingOrionDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* progress_card_host;
    GtkBox* progress_card_content;
    GtkBox* footer_box;

    GtkProgressBar* progress_bar;
    guint progress_timer_id;
    double fraction_downloaded;
};

G_DEFINE_TYPE(UpdatingOrionDialog, updating_orion_dialog, ADW_TYPE_DIALOG)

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

AdwDialog*
updating_orion_dialog_new()
{
    return ADW_DIALOG(g_object_new(UPDATING_ORION_DIALOG_TYPE, NULL));
}

static gboolean
on_progress_bar_timer(UpdatingOrionDialog* win)
{
    gtk_progress_bar_set_fraction(win->progress_bar, win->fraction_downloaded);

    if (win->fraction_downloaded < 1.0) {
        win->fraction_downloaded += 0.01;
    }

    return G_SOURCE_CONTINUE;
}

static void
on_destroy(UpdatingOrionDialog* win, gpointer)
{
    orion::log_info("updating_orion: on_destroy()");

    if (win->progress_timer_id != 0) {
        g_source_remove(win->progress_timer_id);
        win->progress_timer_id = 0;
    }
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_info("updating_orion: on_cancel_clicked()");

    GtkWindow* parent_window = orion::gtk::get_parent_window(GTK_WIDGET(user_data));
    adw_dialog_close(ADW_DIALOG(user_data));

    adw_dialog_present(up_to_date_dialog_new(), GTK_WIDGET(parent_window));
}

static void
updating_orion_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(updating_orion_dialog_parent_class)->map(widget);
    UpdatingOrionDialog* self = UPDATING_ORION_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
updating_orion_dialog_init(UpdatingOrionDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->progress_card_host, GTK_WIDGET(self->progress_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 96, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Updating Cirrus"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "destroy", G_CALLBACK(on_destroy), nullptr);

    // Start the periodic timer
    self->progress_timer_id = g_timeout_add(100, G_SOURCE_FUNC(on_progress_bar_timer), self);
    self->fraction_downloaded = 0.0;
}

static void
updating_orion_dialog_class_init(UpdatingOrionDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = updating_orion_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/updating_orion_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, UpdatingOrionDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, UpdatingOrionDialog, progress_card_host);
    gtk_widget_class_bind_template_child(widget_class, UpdatingOrionDialog, progress_card_content);
    gtk_widget_class_bind_template_child(widget_class, UpdatingOrionDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, UpdatingOrionDialog, progress_bar);
}
