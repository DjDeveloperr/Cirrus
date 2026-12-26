#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <memory>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "extensions_keyboard_shortcuts_dialog.h"
#include "window/accelerator_widget/orion_accelerator_entry.h"

struct _ExtensionsKeyboardShortcutsDialog
{
    AdwDialog parent;
    orion::ExtensionId id;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkLabel* subtitle_label;
    GtkBox* shortcuts_card_host;
    GtkBox* shortcuts_card_content;
    GtkBox* footer_box;
    OrionAcceleratorEntry* activate_accelerator_entry;
    OrionAcceleratorEntry* lock_accelerator_entry;
};

G_DEFINE_TYPE(ExtensionsKeyboardShortcutsDialog, extensions_keyboard_shortcuts_dialog, ADW_TYPE_DIALOG)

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
apply_extension_dto(ExtensionsKeyboardShortcutsDialog* dialog, const orion::ExtensionDto& extension)
{
    if (!extension.name.empty()) {
        adw_dialog_set_title(ADW_DIALOG(dialog), extension.name.c_str());
    }

    unsigned long active_count = 0;
    if (!extension.activate_shortcut.empty()) {
        ++active_count;
    }
    if (!extension.lock_shortcut.empty()) {
        ++active_count;
    }

    char* desc = g_strdup_printf(
        ngettext("%lu active keyboard shortcut", "%lu active keyboard shortcuts", active_count),
        active_count);
    gtk_label_set_text(dialog->subtitle_label, desc);
    g_free(desc);

    orion_accelerator_entry_set_accelerator_from_string(dialog->activate_accelerator_entry, extension.activate_shortcut.c_str());
    orion_accelerator_entry_set_accelerator_from_string(dialog->lock_accelerator_entry, extension.lock_shortcut.c_str());
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_save_clicked(CirrusButton*, gpointer user_data)
{
    ExtensionsKeyboardShortcutsDialog* dialog = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(user_data);
    orion::UpdateExtensionQuery query{};
    query.id = dialog->id;
    query.update_activate_shortcut = true;
    query.activate_shortcut = orion_accelerator_entry_get_accelerator_string(dialog->activate_accelerator_entry);
    query.update_lock_shortcut = true;
    query.lock_shortcut = orion_accelerator_entry_get_accelerator_string(dialog->lock_accelerator_entry);
    global_core_api->update_extension(query, [](orion::UpdateExtensionReply reply){ VERIFY_LOG(reply.err); });

    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_reset_clicked(CirrusButton*, gpointer user_data)
{
    ExtensionsKeyboardShortcutsDialog* dialog = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(user_data);
    orion::GetInstalledExtensionsQuery query{};
    query.ids = {dialog->id};
    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(dialog);
    global_core_api->get_installed_extensions(query, [wrapped_ref](orion::GetInstalledExtensionsReply reply){
        VERIFY_LOG(reply.err);
        ExtensionsKeyboardShortcutsDialog* dlg = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(wrapped_ref->get());
        if (dlg) {
            if (reply.extensions.size() == 1) {
                apply_extension_dto(dlg, reply.extensions.at(0));
            }
            g_object_unref(dlg);
        }
    });
}

static void
extensions_keyboard_shortcuts_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(extensions_keyboard_shortcuts_dialog_parent_class)->map(widget);
    ExtensionsKeyboardShortcutsDialog* self = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
extensions_keyboard_shortcuts_dialog_init(ExtensionsKeyboardShortcutsDialog* win)
{
    std::construct_at(&win->id);
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->shortcuts_card_host, GTK_WIDGET(win->shortcuts_card_content));

    GtkWidget* reset_btn = cirrus_button_new(_("Reset"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(reset_btn, 88, -1);
    g_signal_connect(reset_btn, "clicked", G_CALLBACK(on_reset_clicked), win);
    gtk_box_append(win->footer_box, reset_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(win->footer_box, spacer);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* save_btn = cirrus_button_new(_("Save"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(save_btn, 88, -1);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_clicked), win);
    gtk_box_append(win->footer_box, save_btn);

    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Keyboard Shortcuts"), body, 440, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    // Keep sheet chrome header title synchronized with AdwDialog::title
    GtkWidget* root_box = cirrus_glass_card_get_child(CIRRUS_GLASS_CARD(win->chrome_card));
    GtkWidget* header = root_box ? gtk_widget_get_first_child(root_box) : nullptr;
    if (header && GTK_IS_CENTER_BOX(header)) {
        GtkWidget* title_lbl = gtk_center_box_get_center_widget(GTK_CENTER_BOX(header));
        if (title_lbl && GTK_IS_LABEL(title_lbl)) {
            g_object_bind_property(win, "title", title_lbl, "label", G_BINDING_SYNC_CREATE);
        }
    }
}

AdwDialog*
extensions_keyboard_shortcuts_dialog_new(orion::ExtensionId id)
{
    ExtensionsKeyboardShortcutsDialog* dialog = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(g_object_new(EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG_TYPE, NULL));
    dialog->id = id;

    orion::GetInstalledExtensionsQuery query{};
    query.ids = {id};
    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(dialog);
    global_core_api->get_installed_extensions(query, [wrapped_ref](orion::GetInstalledExtensionsReply reply){
        VERIFY_LOG(reply.err);
        ExtensionsKeyboardShortcutsDialog* dlg = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(wrapped_ref->get());
        if (dlg) {
            if (reply.extensions.size() == 1) {
                apply_extension_dto(dlg, reply.extensions.at(0));
            }
            g_object_unref(dlg);
        }
    });

    return ADW_DIALOG(dialog);
}

static void
extensions_keyboard_shortcuts_dialog_finalize(GObject* win)
{
    ExtensionsKeyboardShortcutsDialog* dialog = EXTENSIONS_KEYBOARD_SHORTCUTS_DIALOG(win);
    std::destroy_at(&dialog->id);
    G_OBJECT_CLASS(extensions_keyboard_shortcuts_dialog_parent_class)->finalize(win);
}

static void
extensions_keyboard_shortcuts_dialog_class_init(ExtensionsKeyboardShortcutsDialogClass* klass)
{
    g_type_ensure(ORION_ACCELERATOR_ENTRY_TYPE);

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = extensions_keyboard_shortcuts_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/extensions_keyboard_shortcuts_dialog.ui");
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, subtitle_label);
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, shortcuts_card_host);
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, shortcuts_card_content);
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, activate_accelerator_entry);
    gtk_widget_class_bind_template_child(widget_class, ExtensionsKeyboardShortcutsDialog, lock_accelerator_entry);

    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = extensions_keyboard_shortcuts_dialog_finalize;
}
