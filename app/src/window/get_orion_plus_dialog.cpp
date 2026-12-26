#define ENABLE_VERBOSE_LOGS 0
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "get_orion_plus_dialog.h"

struct _GetOrionPlusDialog
{
	AdwDialog parent;

	GtkWidget* chrome_card;
	GtkBox* sheet_body;
	GtkBox* card_host;
	GtkBox* card_content;
	GtkBox* footer_box;
};

G_DEFINE_TYPE(GetOrionPlusDialog, get_orion_plus_dialog, ADW_TYPE_DIALOG)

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
get_orion_plus_dialog_new()
{
	return ADW_DIALOG(g_object_new(GET_ORION_PLUS_DIALOG_TYPE, NULL));
}

static void
on_destroy(GetOrionPlusDialog*)
{
	orion::log_verbose("get_orion_plus: on_destroy()");
}

static void
on_close_button_clicked(CirrusButton*, gpointer user_data)
{
	orion::log_info("get_orion_plus: on_close_button_clicked()");

	adw_dialog_close(ADW_DIALOG(user_data));
}

static void
get_orion_plus_dialog_map(GtkWidget* widget)
{
	GTK_WIDGET_CLASS(get_orion_plus_dialog_parent_class)->map(widget);
	GetOrionPlusDialog* self = GET_ORION_PLUS_DIALOG(widget);
	if (self->chrome_card) {
		cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
	}
}

static void
get_orion_plus_dialog_init(GetOrionPlusDialog* win)
{
	gtk_widget_init_template(GTK_WIDGET(win));
	adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
	adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

	wrap_in_section_card(win->card_host, GTK_WIDGET(win->card_content));

	GtkWidget* close_btn = cirrus_button_new(_("Close"), CK_BUTTON_PRIMARY);
	gtk_widget_set_size_request(close_btn, 92, -1);
	g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_button_clicked), win);
	gtk_box_append(win->footer_box, close_btn);

	GtkWidget* body = GTK_WIDGET(win->sheet_body);
	g_object_ref(body);
	adw_dialog_set_child(ADW_DIALOG(win), nullptr);
	win->chrome_card = cirrus_sheet_chrome_new(_("Get Cirrus+"), body, 560, ADW_DIALOG(win));
	g_object_unref(body);
	adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), nullptr);
}

static void
get_orion_plus_dialog_class_init(GetOrionPlusDialogClass* klass)
{
	GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
	widget_class->map = get_orion_plus_dialog_map;
	gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/get_orion_plus_dialog.ui");

	gtk_widget_class_bind_template_child(widget_class, GetOrionPlusDialog, sheet_body);
	gtk_widget_class_bind_template_child(widget_class, GetOrionPlusDialog, card_host);
	gtk_widget_class_bind_template_child(widget_class, GetOrionPlusDialog, card_content);
	gtk_widget_class_bind_template_child(widget_class, GetOrionPlusDialog, footer_box);
}
