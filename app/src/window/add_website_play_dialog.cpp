#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "add_website_play_dialog.h"

struct _AddWebsitePlayDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* form_card_host;
    GtkBox* form_card_content;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(AddWebsitePlayDialog, add_website_play_dialog, ADW_TYPE_DIALOG)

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
on_close_button_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_add_website_play_dialog_map(AddWebsitePlayDialog* self)
{
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
add_website_play_dialog_new()
{
    return ADW_DIALOG(g_object_new(ADD_WEBSITE_PLAY_DIALOG_TYPE, NULL));
}

static void
add_website_play_dialog_init(AddWebsitePlayDialog* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->form_card_host, GTK_WIDGET(win->form_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_close_button_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* add_btn = cirrus_button_new(_("Add"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(add_btn, 88, -1);
    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_close_button_clicked), win);
    gtk_box_append(win->footer_box, add_btn);

    // Reparent template sheet_body into pure-GPU CirrusKit sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Add Website Auto-Play"), body, 440, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    g_signal_connect(win, "map", G_CALLBACK(on_add_website_play_dialog_map), NULL);
}

static void
add_website_play_dialog_class_init(AddWebsitePlayDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/add_website_play_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, AddWebsitePlayDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, AddWebsitePlayDialog, form_card_host);
    gtk_widget_class_bind_template_child(widget_class, AddWebsitePlayDialog, form_card_content);
    gtk_widget_class_bind_template_child(widget_class, AddWebsitePlayDialog, footer_box);
}
