#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <utility>

#include <common/src/uri.h>
#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "add_website_dialog.h"

namespace {

struct AddWebsiteDialogContext {
    orion::ProfileId profile_id;
    std::string key_name;
    std::string type;
    std::vector<AddWebsiteDialogSettingOption> options;
};

}

struct _AddWebsiteDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* form_card_host;
    GtkBox* form_card_content;
    GtkBox* footer_box;

    CirrusButton* cancel_button;
    CirrusButton* add_button;
    GtkEntry* website_entry;
    GtkDropDown* value_drop_down;
    AddWebsiteDialogContext* context;
};

G_DEFINE_TYPE(AddWebsiteDialog, add_website_dialog, ADW_TYPE_DIALOG)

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
add_website_dialog_update_options(AddWebsiteDialog* dialog)
{
    GtkStringList* model = gtk_string_list_new(nullptr);
    if (dialog->context) {
        for (const AddWebsiteDialogSettingOption& option : dialog->context->options) {
            gtk_string_list_append(model, option.label.c_str());
        }
    }

    gtk_drop_down_set_model(dialog->value_drop_down, G_LIST_MODEL(model));
    g_object_unref(model);
    gtk_drop_down_set_selected(dialog->value_drop_down, 0);
    gtk_widget_set_sensitive(GTK_WIDGET(dialog->add_button), dialog->context && !dialog->context->options.empty());
}

AdwDialog*
add_website_dialog_new(
    orion::ProfileId profile_id,
    const std::string& key_name,
    const std::string& type,
    std::vector<AddWebsiteDialogSettingOption> options)
{
    AddWebsiteDialog* dialog = ADD_WEBSITE_DIALOG(g_object_new(ADD_WEBSITE_DIALOG_TYPE, NULL));
    delete dialog->context;
    dialog->context = new AddWebsiteDialogContext{
        .profile_id = profile_id,
        .key_name = key_name,
        .type = type,
        .options = std::move(options),
    };
    add_website_dialog_update_options(dialog);
    return ADW_DIALOG(dialog);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static std::string
add_website_dialog_normalized_website(GtkEntry* entry)
{
    char* stripped = g_strdup(gtk_editable_get_text(GTK_EDITABLE(entry)));
    g_strstrip(stripped);
    std::string input = stripped;
    g_free(stripped);

    if (input.empty()) return input;

    orion::Uri uri = orion::Uri::parse_user_input(input.c_str());
    if (!uri.authority().empty()) return uri.authority();
    return input;
}

static void
on_add_clicked(CirrusButton*, gpointer user_data)
{
    AddWebsiteDialog* dialog = ADD_WEBSITE_DIALOG(user_data);
    if (!dialog->context || dialog->context->options.empty()) return;

    std::string website = add_website_dialog_normalized_website(dialog->website_entry);
    if (website.empty()) return;

    guint selected = gtk_drop_down_get_selected(dialog->value_drop_down);
    if (selected >= dialog->context->options.size()) return;

    const AddWebsiteDialogSettingOption& option = dialog->context->options[selected];
    orion::SetSettingQuery query{
        .profile_id = dialog->context->profile_id,
        .key = global_core_api->get_website_setting_key(website, dialog->context->key_name),
        .realm = global_core_api->get_website_setting_realm(),
        .key_name = dialog->context->key_name,
        .type = dialog->context->type,
        .value = option.value,
    };

    global_core_api->set_setting_raw(query, [](orion::SetSettingReply<std::string> reply) {
        VERIFY_LOG(reply.err);
    });

    adw_dialog_close(ADW_DIALOG(dialog));
}

static void
on_add_website_dialog_map(AddWebsiteDialog* self)
{
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
add_website_dialog_init(AddWebsiteDialog* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->form_card_host, GTK_WIDGET(win->form_card_content));

    win->cancel_button = CIRRUS_BUTTON(cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY));
    gtk_widget_set_size_request(GTK_WIDGET(win->cancel_button), 88, -1);
    gtk_box_append(win->footer_box, GTK_WIDGET(win->cancel_button));

    win->add_button = CIRRUS_BUTTON(cirrus_button_new(_("Add"), CK_BUTTON_PRIMARY));
    gtk_widget_set_size_request(GTK_WIDGET(win->add_button), 88, -1);
    gtk_box_append(win->footer_box, GTK_WIDGET(win->add_button));

    // Reparent template sheet_body into pure-GPU CirrusKit sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Add Website"), body, 440, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    add_website_dialog_update_options(win);

    g_signal_connect(win, "map", G_CALLBACK(on_add_website_dialog_map), NULL);
    g_signal_connect(win->cancel_button, "clicked", G_CALLBACK(on_cancel_clicked), win);
    g_signal_connect(win->add_button, "clicked", G_CALLBACK(on_add_clicked), win);
}

static void
add_website_dialog_finalize(GObject* object)
{
    AddWebsiteDialog* dialog = ADD_WEBSITE_DIALOG(object);
    delete dialog->context;
    dialog->context = nullptr;

    G_OBJECT_CLASS(add_website_dialog_parent_class)->finalize(object);
}

static void
add_website_dialog_class_init(AddWebsiteDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = add_website_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/add_website_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, AddWebsiteDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, AddWebsiteDialog, form_card_host);
    gtk_widget_class_bind_template_child(widget_class, AddWebsiteDialog, form_card_content);
    gtk_widget_class_bind_template_child(widget_class, AddWebsiteDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, AddWebsiteDialog, website_entry);
    gtk_widget_class_bind_template_child(widget_class, AddWebsiteDialog, value_drop_down);
}
