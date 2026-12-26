#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "visit_unsecure_website_dialog.h"
#include "util/text_util.h"

struct _VisitUnsecureWebsiteDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(VisitUnsecureWebsiteDialog, visit_unsecure_website_dialog, ADW_TYPE_DIALOG)

enum {
    ALLOW_ONCE,
    ALWAYS_ALLOW_FOR_THIS_SITE,
    CANCEL,
    LAST_SIGNAL
};

static guint signals[LAST_SIGNAL] = {0};

AdwDialog*
visit_unsecure_website_dialog_new()
{
    VisitUnsecureWebsiteDialog* dialog = VISIT_UNSECURE_WEBSITE_DIALOG(g_object_new(VISIT_UNSECURE_WEBSITE_DIALOG_TYPE, NULL));
    return ADW_DIALOG(dialog);
}

static void
on_allow_once_button_clicked(CirrusButton*, gpointer user_data)
{
    VisitUnsecureWebsiteDialog* self = VISIT_UNSECURE_WEBSITE_DIALOG(user_data);
    g_signal_emit(self, signals[ALLOW_ONCE], 0);
    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_allow_always_button_clicked(CirrusButton*, gpointer user_data)
{
    VisitUnsecureWebsiteDialog* self = VISIT_UNSECURE_WEBSITE_DIALOG(user_data);
    g_signal_emit(self, signals[ALWAYS_ALLOW_FOR_THIS_SITE], 0);
    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_cancel_button_clicked(CirrusButton*, gpointer user_data)
{
    VisitUnsecureWebsiteDialog* self = VISIT_UNSECURE_WEBSITE_DIALOG(user_data);
    g_signal_emit(self, signals[CANCEL], 0);
    adw_dialog_close(ADW_DIALOG(self));
}

static void
visit_unsecure_website_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(visit_unsecure_website_dialog_parent_class)->map(widget);
    VisitUnsecureWebsiteDialog* self = VISIT_UNSECURE_WEBSITE_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
visit_unsecure_website_dialog_init(VisitUnsecureWebsiteDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* allow_once_btn = cirrus_button_new(_("Allow Once"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_hexpand(allow_once_btn, TRUE);
    g_signal_connect(allow_once_btn, "clicked", G_CALLBACK(on_allow_once_button_clicked), self);
    gtk_box_append(self->footer_box, allow_once_btn);

    GtkWidget* allow_always_btn = cirrus_button_new(_("Always Allow for This Website"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_hexpand(allow_always_btn, TRUE);
    g_signal_connect(allow_always_btn, "clicked", G_CALLBACK(on_allow_always_button_clicked), self);
    gtk_box_append(self->footer_box, allow_always_btn);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(cancel_btn, TRUE);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_button_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Visit Unsecure Website"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
visit_unsecure_website_dialog_class_init(VisitUnsecureWebsiteDialogClass* klass)
{
    signals[ALLOW_ONCE] = g_signal_new(
        "allow-once",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        NULL,
        NULL,
        NULL,
        G_TYPE_NONE,
        0
    );
    signals[ALWAYS_ALLOW_FOR_THIS_SITE] = g_signal_new(
        "always-allow-for-this-site",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        NULL,
        NULL,
        NULL,
        G_TYPE_NONE,
        0
    );
    signals[CANCEL] = g_signal_new(
        "cancel",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        NULL,
        NULL,
        NULL,
        G_TYPE_NONE,
        0
    );

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = visit_unsecure_website_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/visit_unsecure_website_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, VisitUnsecureWebsiteDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, VisitUnsecureWebsiteDialog, footer_box);
}
