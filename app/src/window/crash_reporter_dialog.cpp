#include <glib/gi18n.h>

#include "cirruskit/cirrus_controls.h"
#include "crash_reporter_dialog.h"

struct _CrashReporterDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* details_card_host;
    GtkBox* details_card_content;
    GtkBox* options_card_host;
    GtkBox* options_card_content;
    GtkBox* footer_box;

    GtkTextView* details_text_view;
};

G_DEFINE_TYPE(CrashReporterDialog, crash_reporter_dialog, ADW_TYPE_DIALOG)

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
crash_reporter_dialog_new()
{
    return ADW_DIALOG(g_object_new(CRASH_REPORTER_DIALOG_TYPE, NULL));
}

static void
on_dont_send_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_send_crash_log_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
crash_reporter_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(crash_reporter_dialog_parent_class)->map(widget);
    CrashReporterDialog* self = CRASH_REPORTER_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
crash_reporter_dialog_init(CrashReporterDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkTextBuffer* buffer = gtk_text_view_get_buffer(self->details_text_view);
    gtk_text_buffer_set_text(buffer, "{\"app_name\":\"Cirrus\",\"timestamp\":\"2025-04-04 16:44:39.00+02:00\"}", -1);

    wrap_in_section_card(self->details_card_host, GTK_WIDGET(self->details_card_content));
    wrap_in_section_card(self->options_card_host, GTK_WIDGET(self->options_card_content));

    GtkWidget* dont_send_btn = cirrus_button_new(_("Don’t Send"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(dont_send_btn, 104, -1);
    g_signal_connect(dont_send_btn, "clicked", G_CALLBACK(on_dont_send_clicked), self);
    gtk_box_append(self->footer_box, dont_send_btn);

    GtkWidget* send_btn = cirrus_button_new(_("Send Crash Log"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(send_btn, 136, -1);
    g_signal_connect(send_btn, "clicked", G_CALLBACK(on_send_crash_log_clicked), self);
    gtk_box_append(self->footer_box, send_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Crash Reporter"), body, 460, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
crash_reporter_dialog_class_init(CrashReporterDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = crash_reporter_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/crash_reporter_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, details_card_host);
    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, details_card_content);
    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, options_card_host);
    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, options_card_content);
    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, CrashReporterDialog, details_text_view);
}
