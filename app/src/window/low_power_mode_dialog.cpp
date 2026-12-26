#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "low_power_mode_dialog.h"
#include "window/main_window/main_window.h"

struct _LowPowerModeDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(LowPowerModeDialog, low_power_mode_dialog, ADW_TYPE_DIALOG)

AdwDialog*
low_power_mode_dialog_new()
{
    return ADW_DIALOG(g_object_new(LOW_POWER_MODE_DIALOG_TYPE, NULL));
}

static void
on_enable_button_clicked(CirrusButton* button, gpointer user_data)
{
    orion::log_debug("low_power_mode: on_enable_button_clicked");

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(button));
    if (!root || !MAIN_IS_WINDOW(root)) {
        orion::log_error("low_power_mode: on_enable_button_clicked: failed to get MainWindow");
        return;
    }

    MainWindow* win = MAIN_WINDOW(root);
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    LowPowerModeDialog* dialog = LOW_POWER_MODE_DIALOG(user_data);
    orion::gtk::WeakRefWrapper dialog_weak(GTK_WIDGET(dialog));

    global_core_api->set_setting(profile_id, orion::settings::general::low_power_mode, true,
    [dialog_weak](orion::SetSettingReply<bool> reply){
        VERIFY_LOG(reply.err);
        orion::log_debug("low_power_mode: new_value=%d", reply.new_value);

        auto dialog_strong = dialog_weak.lock();
        if (!dialog_strong) return;
        LowPowerModeDialog* dialog = LOW_POWER_MODE_DIALOG(dialog_strong.get());

        adw_dialog_close(ADW_DIALOG(dialog));
    });
}

static void
on_close_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("low_power_mode: on_close_button_clicked");

    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
low_power_mode_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(low_power_mode_dialog_parent_class)->map(widget);
    LowPowerModeDialog* self = LOW_POWER_MODE_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
low_power_mode_dialog_init(LowPowerModeDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 92, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_close_button_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* enable_btn = cirrus_button_new(_("Enable"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(enable_btn, 96, -1);
    g_signal_connect(enable_btn, "clicked", G_CALLBACK(on_enable_button_clicked), self);
    gtk_box_append(self->footer_box, enable_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Low Power Mode"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
low_power_mode_dialog_class_init(LowPowerModeDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = low_power_mode_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/low_power_mode_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, LowPowerModeDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, LowPowerModeDialog, footer_box);
}
