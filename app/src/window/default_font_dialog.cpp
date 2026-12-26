#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "default_font_dialog.h"

struct _DefaultFontDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* default_font_card_host;
    GtkBox* default_font_card_content;
    GtkBox* mono_font_card_host;
    GtkBox* mono_font_card_content;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(DefaultFontDialog, default_font_dialog, ADW_TYPE_DIALOG)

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
default_font_dialog_new()
{
    return ADW_DIALOG(g_object_new(DEFAULT_FONT_DIALOG_TYPE, NULL));
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_done_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
default_font_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(default_font_dialog_parent_class)->map(widget);
    DefaultFontDialog* self = G_TYPE_CHECK_INSTANCE_CAST(widget, DEFAULT_FONT_DIALOG_TYPE, DefaultFontDialog);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
default_font_dialog_init(DefaultFontDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->default_font_card_host, GTK_WIDGET(self->default_font_card_content));
    wrap_in_section_card(self->mono_font_card_host, GTK_WIDGET(self->mono_font_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* done_btn = cirrus_button_new(_("Done"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(done_btn, 88, -1);
    gtk_widget_set_sensitive(done_btn, FALSE); // TODO: implement this
    g_signal_connect(done_btn, "clicked", G_CALLBACK(on_done_clicked), self);
    gtk_box_append(self->footer_box, done_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Default Fonts"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
default_font_dialog_class_init(DefaultFontDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = default_font_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/default_font_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, DefaultFontDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, DefaultFontDialog, default_font_card_host);
    gtk_widget_class_bind_template_child(widget_class, DefaultFontDialog, default_font_card_content);
    gtk_widget_class_bind_template_child(widget_class, DefaultFontDialog, mono_font_card_host);
    gtk_widget_class_bind_template_child(widget_class, DefaultFontDialog, mono_font_card_content);
    gtk_widget_class_bind_template_child(widget_class, DefaultFontDialog, footer_box);
}
