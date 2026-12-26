#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "log_in_to_kagi_dialog.h"

struct _LogInToKagiDialog
{
	AdwDialog parent;

	GtkWidget* chrome_card;
	GtkBox* sheet_body;
	GtkBox* card_host;
	GtkBox* card_content;
	GtkBox* footer_box;
};

G_DEFINE_TYPE(LogInToKagiDialog, log_in_to_kagi_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
	g_object_ref(child);
	gtk_box_remove(host, child);
	GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
	cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 20, 20, 20, 20);
	gtk_widget_set_hexpand(card, TRUE);
	cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
	gtk_box_append(host, card);
	g_object_unref(child);
}

AdwDialog*
log_in_to_kagi_dialog_new()
{
	return ADW_DIALOG(g_object_new(LOG_IN_TO_KAGI_DIALOG_TYPE, NULL));
}

static void
on_close_button_clicked(CirrusButton*, gpointer user_data)
{
	adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_destroy(LogInToKagiDialog*)
{
}

static void
log_in_to_kagi_dialog_map(GtkWidget* widget)
{
	GTK_WIDGET_CLASS(log_in_to_kagi_dialog_parent_class)->map(widget);
	LogInToKagiDialog* self = LOG_IN_TO_KAGI_DIALOG(widget);
	if (self->chrome_card) {
		cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
	}
}

static void
log_in_to_kagi_dialog_init(LogInToKagiDialog* self)
{
	gtk_widget_init_template(GTK_WIDGET(self));
	adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
	adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

	wrap_in_section_card(self->card_host, GTK_WIDGET(self->card_content));

	GtkWidget* close_btn = cirrus_button_new(_("Close"), CK_BUTTON_PRIMARY);
	gtk_widget_set_size_request(close_btn, 92, -1);
	g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_button_clicked), self);
	gtk_box_append(self->footer_box, close_btn);

	GtkWidget* body = GTK_WIDGET(self->sheet_body);
	g_object_ref(body);
	adw_dialog_set_child(ADW_DIALOG(self), nullptr);
	self->chrome_card = cirrus_sheet_chrome_new(_("Log in to Kagi"), body, 560, ADW_DIALOG(self));
	g_object_unref(body);
	adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

	g_signal_connect(self, "destroy", G_CALLBACK(on_destroy), nullptr);
}

static void
log_in_to_kagi_dialog_class_init(LogInToKagiDialogClass* klass)
{
	GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
	widget_class->map = log_in_to_kagi_dialog_map;
	gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/log_in_to_kagi_dialog.ui");

	gtk_widget_class_bind_template_child(widget_class, LogInToKagiDialog, sheet_body);
	gtk_widget_class_bind_template_child(widget_class, LogInToKagiDialog, card_host);
	gtk_widget_class_bind_template_child(widget_class, LogInToKagiDialog, card_content);
	gtk_widget_class_bind_template_child(widget_class, LogInToKagiDialog, footer_box);
}
