#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include <common/src/log.h>
#include <util/text_util.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "import_csv_passwords_dialog.h"
#include "window/bookmarks_dialog.h"

struct _ImportCsvPasswordsDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* not_imported_card_host;
    GtkBox* not_imported_card_content;
    GtkBox* footer_box;

    uint n_imported;
    std::vector<orion::PasswordItemDto> not_imported_items;
    GtkLabel* title_label;
    GtkListBox* not_imported_passwords_list_box;
    CirrusButton* open_passwords_button;
};

G_DEFINE_TYPE(ImportCsvPasswordsDialog, import_csv_passwords_dialog, ADW_TYPE_DIALOG)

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
    ImportCsvPasswordsDialog* self = APP_IMPORT_CSV_PASSWORDS_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
set_title_label(ImportCsvPasswordsDialog* self)
{
    // This translation approach will probably not work well for some languages and
    // may need to be revisited in the future
    std::string s1 = orion::text::ngettext_string(
        "%1$u password",
        "%1$u passwords",
        self->n_imported
    );

    std::string s2 = orion::text::ngettext_string(
        "%1$u password",
        "%1$u passwords",
        static_cast<uint>(self->not_imported_items.size())
    );

    std::string title = orion::text::translatef(
        "Cirrus successfully imported %1$s, but was unable to import"
        " %2$s because Cirrus already had passwords saved for those"
        " websites and user names.",
        s1.c_str(), s2.c_str()
    );
    gtk_label_set_text(self->title_label, title.c_str());
}

static void
populate_list_box(ImportCsvPasswordsDialog* self)
{
    for (const orion::PasswordItemDto& item : self->not_imported_items)
    {
        std::string row_text = item.url + " — " /* em dash */ + item.username;
        GtkWidget* row_label = gtk_label_new(row_text.c_str());
        gtk_widget_set_halign(row_label, GTK_ALIGN_START);
        gtk_widget_add_css_class(row_label, "cirrus-row-subtitle");
        GtkListBoxRow* row = GTK_LIST_BOX_ROW(gtk_list_box_row_new());
        gtk_list_box_row_set_child(row, row_label);
        gtk_list_box_append(self->not_imported_passwords_list_box, GTK_WIDGET(row));
    }
}

static void
set_open_passwords_button_visible(ImportCsvPasswordsDialog* self, bool visible)
{
    gtk_widget_set_visible(GTK_WIDGET(self->open_passwords_button), visible);
}

AdwDialog*
import_csv_passwords_dialog_new()
{
    return ADW_DIALOG(g_object_new(IMPORT_CSV_PASSWORDS_DIALOG_TYPE, NULL));
}

AdwDialog*
import_csv_passwords_dialog_new_for_import_result(ImportCsvPasswordsDialogOptions options)
{
    ImportCsvPasswordsDialog* self = APP_IMPORT_CSV_PASSWORDS_DIALOG(import_csv_passwords_dialog_new());

    self->n_imported = options.n_imported;
    self->not_imported_items = options.not_imported_items;

    set_title_label(self);
    populate_list_box(self);
    set_open_passwords_button_visible(self, options.show_open_passwords_button);

    return ADW_DIALOG(self);
}

static void
on_ok_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_open_password_preferences_clicked(CirrusButton*, gpointer user_data)
{
    AdwDialog* self = ADW_DIALOG(user_data);
    GtkWidget* parent = gtk_widget_get_parent(GTK_WIDGET(self));
    adw_dialog_close(self);

    AdwDialog* bookmarks_dialog = bookmarks_dialog_new();
    bookmarks_dialog_sidebar_select(BOOKMARKS_DIALOG(bookmarks_dialog), 3); // Passwords page
    adw_dialog_present(bookmarks_dialog, parent);
}

static void
import_csv_passwords_dialog_finalize(GObject* object)
{
    ImportCsvPasswordsDialog* self = APP_IMPORT_CSV_PASSWORDS_DIALOG(object);

    std::destroy_at(&self->not_imported_items);

    G_OBJECT_CLASS(import_csv_passwords_dialog_parent_class)->finalize(object);
}

static void
import_csv_passwords_dialog_init(ImportCsvPasswordsDialog* self)
{
    std::construct_at(&self->not_imported_items);

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->not_imported_card_host, GTK_WIDGET(self->not_imported_card_content), 10, 14);

    GtkWidget* open_pw_btn = cirrus_button_new(_("Open Password Preferences…"), CK_BUTTON_SECONDARY);
    g_signal_connect(open_pw_btn, "clicked", G_CALLBACK(on_open_password_preferences_clicked), self);
    gtk_box_append(self->footer_box, open_pw_btn);
    self->open_passwords_button = CIRRUS_BUTTON(open_pw_btn);

    GtkWidget* ok_btn = cirrus_button_new(_("OK"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(ok_btn, 88, -1);
    g_signal_connect(ok_btn, "clicked", G_CALLBACK(on_ok_clicked), self);
    gtk_box_append(self->footer_box, ok_btn);

    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Import Passwords"), body, 460, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
import_csv_passwords_dialog_class_init(ImportCsvPasswordsDialogClass* klass)
{
    G_OBJECT_CLASS(klass)->finalize = import_csv_passwords_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/import_csv_passwords_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ImportCsvPasswordsDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ImportCsvPasswordsDialog, not_imported_card_host);
    gtk_widget_class_bind_template_child(widget_class, ImportCsvPasswordsDialog, not_imported_card_content);
    gtk_widget_class_bind_template_child(widget_class, ImportCsvPasswordsDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, ImportCsvPasswordsDialog, title_label);
    gtk_widget_class_bind_template_child(widget_class, ImportCsvPasswordsDialog, not_imported_passwords_list_box);
}
