#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "up_to_date_dialog.h"

struct _UpToDateDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* promo_card_host;
    GtkBox* promo_card_content;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(UpToDateDialog, up_to_date_dialog, ADW_TYPE_DIALOG)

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
up_to_date_dialog_new()
{
    return ADW_DIALOG(g_object_new(UP_TO_DATE_DIALOG_TYPE, NULL));
}

static void
on_destroy(UpToDateDialog*, gpointer)
{
    orion::log_info("up_to_date: on_destroy()");
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_info("up_to_date: on_cancel_clicked()");

    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_get_plus_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
up_to_date_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(up_to_date_dialog_parent_class)->map(widget);
    UpToDateDialog* self = UP_TO_DATE_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
up_to_date_dialog_init(UpToDateDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->promo_card_host, GTK_WIDGET(self->promo_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 92, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* plus_btn = cirrus_button_new(_("Get Cirrus+"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(plus_btn, 112, -1);
    g_signal_connect(plus_btn, "clicked", G_CALLBACK(on_get_plus_clicked), self);
    gtk_box_append(self->footer_box, plus_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Cirrus Up-to-Date"), body, 400, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "destroy", G_CALLBACK(on_destroy), nullptr);
}

static void
up_to_date_dialog_class_init(UpToDateDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = up_to_date_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/up_to_date_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, UpToDateDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, UpToDateDialog, promo_card_host);
    gtk_widget_class_bind_template_child(widget_class, UpToDateDialog, promo_card_content);
    gtk_widget_class_bind_template_child(widget_class, UpToDateDialog, footer_box);
}
