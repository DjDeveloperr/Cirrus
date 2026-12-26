#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <memory>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "delete_verification_code_dialog.h"

struct _DeleteVerificationCodeDialog
{
    AdwDialog parent;

    std::function<void(gpointer)>* delete_cb;
    gpointer delete_cb_user_data;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(DeleteVerificationCodeDialog, delete_verification_code_dialog, ADW_TYPE_DIALOG)

AdwDialog*
delete_verification_code_dialog_new()
{
    return ADW_DIALOG(g_object_new(DELETE_VERIFICATION_CODE_DIALOG_TYPE, NULL));
}

static void
on_delete_clicked(CirrusButton*, gpointer user_data)
{
    DeleteVerificationCodeDialog* self = DELETE_VERIFICATION_CODE_DIALOG(user_data);
    if (self->delete_cb && *self->delete_cb) {
        (*self->delete_cb)(self->delete_cb_user_data);
    }
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

void
delete_verification_code_dialog_set_delete_cb(
    DeleteVerificationCodeDialog* self, std::function<void(gpointer)> cb, gpointer user_data
)
{
    if (!self->delete_cb) {
        self->delete_cb = new std::function<void(gpointer)>(std::move(cb));
    } else {
        *self->delete_cb = std::move(cb);
    }
    self->delete_cb_user_data = user_data;
}

static void
delete_verification_code_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(delete_verification_code_dialog_parent_class)->map(widget);
    DeleteVerificationCodeDialog* self = DELETE_VERIFICATION_CODE_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
delete_verification_code_dialog_finalize(GObject* object)
{
    DeleteVerificationCodeDialog* self = DELETE_VERIFICATION_CODE_DIALOG(object);

    delete self->delete_cb;
    self->delete_cb = nullptr;

    G_OBJECT_CLASS(delete_verification_code_dialog_parent_class)->finalize(object);
}

static void
delete_verification_code_dialog_init(DeleteVerificationCodeDialog* self)
{
    self->delete_cb = nullptr;

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* delete_btn = cirrus_button_new(_("Delete Verification Code"), CK_BUTTON_DESTRUCTIVE);
    g_signal_connect(delete_btn, "clicked", G_CALLBACK(on_delete_clicked), self);
    gtk_box_append(self->footer_box, delete_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Delete Verification Code"), body, 400, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
delete_verification_code_dialog_class_init(DeleteVerificationCodeDialogClass* klass)
{
    G_OBJECT_CLASS(klass)->finalize = delete_verification_code_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = delete_verification_code_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/delete_verification_code_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, DeleteVerificationCodeDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, DeleteVerificationCodeDialog, footer_box);
}
