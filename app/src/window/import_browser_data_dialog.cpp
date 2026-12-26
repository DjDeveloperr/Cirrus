#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <cstring>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "import_browser_data_dialog.h"
#include "import_from_browser_dialog.h"
#include "import_from_extension_dialog.h"

struct _ImportBrowserDataDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* sources_card_host;
    GtkBox* sources_card_content;
    GtkBox* footer_box;
    GtkListBox* list_box;
};

G_DEFINE_TYPE(ImportBrowserDataDialog, import_browser_data_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child, int pad_v, int pad_h)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), pad_v, pad_h, pad_v, pad_h);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
on_dialog_map(GtkWidget* widget, gpointer)
{
    ImportBrowserDataDialog* self = IMPORT_BROWSER_DATA_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
import_browser_data_dialog_new()
{
    return ADW_DIALOG(g_object_new(IMPORT_BROWSER_DATA_DIALOG_TYPE, NULL));
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_import_clicked(CirrusButton*, gpointer user_data)
{
    ImportBrowserDataDialog* self = IMPORT_BROWSER_DATA_DIALOG(user_data);
    GtkListBoxRow* row = gtk_list_box_get_selected_row(self->list_box);
    if (!row) {
        return;
    }

    const char* name = gtk_widget_get_name(GTK_WIDGET(row));
    orion::log_debug("on_import_clicked: name:%s", name);

    GtkWidget* parent = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(self)));
    if (!parent) {
        parent = GTK_WIDGET(self);
    }

    adw_dialog_close(ADW_DIALOG(self));

    if (std::strcmp(name, "browser") == 0) {
        adw_dialog_present(import_from_browser_dialog_new(), parent);
    } else if (std::strcmp(name, "extension") == 0) {
        adw_dialog_present(import_from_extension_dialog_new(), parent);
    }
}

static void
import_browser_data_dialog_init(ImportBrowserDataDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->sources_card_host, GTK_WIDGET(self->sources_card_content), 6, 8);

    if (GtkListBoxRow* first = gtk_list_box_get_row_at_index(self->list_box, 0)) {
        gtk_list_box_select_row(self->list_box, first);
    }

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* import_btn = cirrus_button_new(_("Import"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(import_btn, 96, -1);
    g_signal_connect(import_btn, "clicked", G_CALLBACK(on_import_clicked), self);
    gtk_box_append(self->footer_box, import_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Import Browser Data"), body, 440, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
import_browser_data_dialog_class_init(ImportBrowserDataDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/import_browser_data_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ImportBrowserDataDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ImportBrowserDataDialog, sources_card_host);
    gtk_widget_class_bind_template_child(widget_class, ImportBrowserDataDialog, sources_card_content);
    gtk_widget_class_bind_template_child(widget_class, ImportBrowserDataDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, ImportBrowserDataDialog, list_box);
}
