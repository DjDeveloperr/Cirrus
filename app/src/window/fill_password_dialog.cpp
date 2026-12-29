#include <algorithm>
#include <cstring>
#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "fill_password_dialog.h"
#include "window/main_window/main_window.h"
#include "data_item/passwords_columnview_item.h"
#include "platform/user_auth/user_auth.h"
#include "common/src/ptr_util.h"

#include <common/src/defer.h>

struct _FillPasswordDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* list_card_host;
    GtkBox* list_card_content;
    GtkBox* footer_box;

    GtkEntry* search_entry;
    GtkColumnView* column_view;
    GtkWidget* cancel_button;
    CirrusButton* fill_button;
    GtkSingleSelection* selection;
    FillPasswordDialogResultCb result_cb;
    gpointer cb_user_data;
    uint64_t search_gen;
    guint search_debounce_id;
};

G_DEFINE_TYPE(FillPasswordDialog, fill_password_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 8, 10, 8, 10);
    gtk_widget_set_hexpand(card, TRUE);
    gtk_widget_set_vexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

AdwDialog*
fill_password_dialog_new(FillPasswordDialogResultCb cb, gpointer user_data)
{
    FillPasswordDialog* self = APP_FILL_PASSWORD_DIALOG(g_object_new(FILL_PASSWORD_DIALOG_TYPE, NULL));
    self->result_cb = cb;
    self->cb_user_data = user_data;
    return ADW_DIALOG(self);
}

void
fill_password_dialog_set_search_text(FillPasswordDialog* dialog, const char* text)
{
    if (!dialog || !APP_IS_FILL_PASSWORD_DIALOG(dialog) || !dialog->search_entry) {
        return;
    }
    gtk_editable_set_text(GTK_EDITABLE(dialog->search_entry), text ? text : "");
    gtk_editable_set_position(GTK_EDITABLE(dialog->search_entry), -1);
}

static void
on_fill_button_clicked(CirrusButton*, gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    if (!dialog->result_cb) {
        adw_dialog_close(ADW_DIALOG(dialog));
        return;
    }

    PasswordsColumnviewItem* item = PASSWORDS_COLUMNVIEW_ITEM(gtk_single_selection_get_selected_item(dialog->selection));
    if (!item) {
        orion::log_warning("on_fill_button_clicked: no item selected");
        return;
    }

    const char* url_str = passwords_columnview_item_get_url(item)->str;
    const char* username_str = passwords_columnview_item_get_username(item)->str;
    const char* password_str = passwords_columnview_item_get_password(item)->str;

    std::string website = url_str ? url_str : "";
    orion::Uri uri = orion::Uri::parse_strict(website.c_str());
    if (!uri.authority().empty()) {
        website = uri.authority();
    }
    std::string username = username_str ? username_str : "";
    std::string password = password_str ? password_str : "";

    std::string subtitle = website;
    if (!username.empty()) {
        subtitle = subtitle.empty() ? username : (subtitle + " — " + username);
    }

    orion::gtk::WeakRefWrapper dialog_weak(dialog);
    orion::auth::authenticate_user_async(
        orion::auth::UserAuthRequest{
            .parent = GTK_WIDGET(dialog),
            .title = "Autofill Password",
            .subtitle = std::move(subtitle),
            .action_label = "Autofill",
        },
        [dialog_weak, username = std::move(username), password = std::move(password)](orion::auth::UserAuthResult auth_result) {
            if (!auth_result.verified) {
                return;
            }
            auto dialog_strong = dialog_weak.lock();
            if (!dialog_strong) {
                return;
            }
            FillPasswordDialog* dlg = APP_FILL_PASSWORD_DIALOG(dialog_strong.get());
            if (dlg->result_cb) {
                if (!dlg->result_cb(username, password, dlg->cb_user_data)) {
                    return;
                }
            }
            adw_dialog_close(ADW_DIALOG(dlg));
        });
}

static void
on_cancel_button_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
factory_setup_a(GtkSignalListItemFactory* factory, GObject* object, gpointer user_data)
{
    GtkListItem* list_item = GTK_LIST_ITEM(object);
	GtkWidget* label = gtk_label_new(NULL);
	gtk_widget_set_halign(label, GTK_ALIGN_START);

	gtk_list_item_set_child(list_item, label);
}

static void
factory_bind_a(GtkSignalListItemFactory* factory, GObject* object, gpointer user_data)
{
    GtkListItem* list_item = GTK_LIST_ITEM(object);
    GtkLabel* label = GTK_LABEL(gtk_list_item_get_child(list_item));

	PasswordsColumnviewItem* item = PASSWORDS_COLUMNVIEW_ITEM(gtk_list_item_get_item(list_item));
    std::string website = passwords_columnview_item_get_url(item)->str;

    orion::Uri uri = orion::Uri::parse_strict(website.c_str());
    if (!uri.authority().empty()) {
        website = uri.authority();
    }

    gtk_label_set_text(label, website.c_str());

    GtkWidget* row_widget = orion::gtk::widget_get_column_view_row_widget(GTK_WIDGET(label));
    orion::gtk::remove_click_controller(row_widget);
}


static void
factory_setup_b(GtkSignalListItemFactory* factory, GObject* object, gpointer user_data)
{
	GtkWidget* label = gtk_label_new(NULL);
	gtk_widget_set_halign(label, GTK_ALIGN_START);

	gtk_list_item_set_child(GTK_LIST_ITEM(object), label);
}

static void
factory_bind_b(GtkSignalListItemFactory* factory, GObject* object, gpointer user_data)
{
	GtkLabel* label = GTK_LABEL(gtk_list_item_get_child(GTK_LIST_ITEM(object)));
    
    PasswordsColumnviewItem* item = PASSWORDS_COLUMNVIEW_ITEM(gtk_list_item_get_item(GTK_LIST_ITEM(object)));
	gtk_label_set_text(label, (passwords_columnview_item_get_username(item))->str);
}

static int
column_view_compare_items(gconstpointer item_a, gconstpointer item_b, gpointer user_data)
{
    PasswordsColumnviewItem* actual_item_a = PASSWORDS_COLUMNVIEW_ITEM(const_cast<gpointer>(item_a));
    PasswordsColumnviewItem* actual_item_b = PASSWORDS_COLUMNVIEW_ITEM(const_cast<gpointer>(item_b));
    double seq_num_a = passwords_columnview_item_get_seq_num(actual_item_a);
    double seq_num_b = passwords_columnview_item_get_seq_num(actual_item_b);
    if (seq_num_a > seq_num_b) {
        return 1;
    } else if (seq_num_a < seq_num_b) {
        return -1;
    }
    return 0;
}

static gboolean
transform_selected_to_sensitive(GBinding* binding, const GValue* from_value, GValue* to_value, gpointer user_data)
{
    guint position = g_value_get_uint(from_value);
    g_value_set_boolean(to_value, position != GTK_INVALID_LIST_POSITION);
    return TRUE;
}

static void
reload_items(FillPasswordDialog* dialog)
{
    if (!dialog || !dialog->selection) {
        return;
    }
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(dialog));
    if (!root || !MAIN_IS_WINDOW(root)) {
        return;
    }
    MainWindow* main_win = MAIN_WINDOW(root);
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_win);

    const char* search_str = gtk_editable_get_text(GTK_EDITABLE(dialog->search_entry));

    GListStore* list = G_LIST_STORE(gtk_single_selection_get_model(dialog->selection));
    orion::gtk::WeakRefWrapper dialog_weak(dialog);
    orion::gtk::WeakRefWrapper list_weak(list);
    const uint64_t gen = ++dialog->search_gen;

    orion::GetPasswordItemIdsQuery query{
        .profile_id = profile_id,
        .search_text = search_str ? search_str : "",
    };

    global_core_api->get_password_item_ids(query, [dialog_weak, list_weak, gen](orion::GetPasswordItemIdsReply reply){
        VERIFY_LOG(reply.err);

        auto dialog_check = dialog_weak.lock();
        if (!dialog_check || APP_FILL_PASSWORD_DIALOG(dialog_check.get())->search_gen != gen) {
            return;
        }

        if (reply.ids.empty()) {
            auto list_strong = list_weak.lock();
            if (!list_strong) return;
            g_list_store_remove_all(G_LIST_STORE(list_strong.get()));
            return;
        }

        global_core_api->get_password_items(reply.ids, [dialog_weak, list_weak, gen](orion::GetPasswordItemsReply items_reply){
            VERIFY_LOG(items_reply.err);

            auto dialog_strong = dialog_weak.lock();
            if (!dialog_strong) return;
            FillPasswordDialog* dlg = APP_FILL_PASSWORD_DIALOG(dialog_strong.get());
            if (dlg->search_gen != gen || !dlg->selection) {
                return;
            }

            auto list_strong = list_weak.lock();
            if (!list_strong) return;
            GListStore* list = G_LIST_STORE(list_strong.get());

            g_list_store_remove_all(list);

            for (orion::PasswordItemDto pass_item : items_reply.items) {
                gpointer item = passwords_columnview_item_new_from_dto(pass_item);
                defer([item]{ g_object_unref(item); });
                g_list_store_insert_sorted(list, item, column_view_compare_items, NULL);
            }

            if (g_list_model_get_n_items(G_LIST_MODEL(list)) > 0) {
                gtk_single_selection_set_selected(dlg->selection, 0);
            }
        });
    });
}

static gboolean
on_search_debounce_timeout(gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    dialog->search_debounce_id = 0;
    reload_items(dialog);
    return G_SOURCE_REMOVE;
}

static void
on_search_entry_changed(GtkEditable*, gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    if (!dialog->selection) {
        return;
    }
    if (dialog->search_debounce_id != 0) {
        g_source_remove(dialog->search_debounce_id);
        dialog->search_debounce_id = 0;
    }
    dialog->search_debounce_id = g_timeout_add(45, on_search_debounce_timeout, dialog);
}

static void
on_search_entry_activate(GtkEntry*, gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    if (dialog->selection &&
        gtk_single_selection_get_selected(dialog->selection) != GTK_INVALID_LIST_POSITION) {
        on_fill_button_clicked(nullptr, dialog);
    }
}

static void
on_column_view_activate(GtkColumnView*, guint position, gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    if (!dialog->selection) {
        return;
    }
    gtk_single_selection_set_selected(dialog->selection, position);
    on_fill_button_clicked(nullptr, dialog);
}

static bool
dialog_is_widget_or_descendant_focused(GtkWidget* widget)
{
    if (!widget) {
        return false;
    }
    if (gtk_widget_has_focus(widget)) {
        return true;
    }
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!root) {
        return false;
    }
    GtkWidget* focused = gtk_root_get_focus(root);
    return focused && (focused == widget || gtk_widget_is_ancestor(focused, widget));
}

static gboolean
on_fill_password_dialog_key_pressed(
    GtkEventControllerKey*,
    guint keyval,
    guint,
    GdkModifierType state,
    gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    if (!dialog || !dialog->search_entry) {
        return FALSE;
    }

    const GdkModifierType mods = static_cast<GdkModifierType>(
        state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK)
    );

    // Ctrl+F focuses the search box
    if ((state & GDK_CONTROL_MASK) && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        gtk_widget_grab_focus(GTK_WIDGET(dialog->search_entry));
        gtk_editable_select_region(GTK_EDITABLE(dialog->search_entry), 0, -1);
        return TRUE;
    }

    // Up/Down moves selection in the password list without leaving the search box
    if (mods == 0 && (keyval == GDK_KEY_Down || keyval == GDK_KEY_Up)) {
        if (dialog->selection) {
            GListModel* model = G_LIST_MODEL(dialog->selection);
            const guint n_items = g_list_model_get_n_items(model);
            if (n_items > 0) {
                const guint cur = gtk_single_selection_get_selected(dialog->selection);
                guint next = 0;
                if (cur == GTK_INVALID_LIST_POSITION) {
                    next = 0;
                } else if (keyval == GDK_KEY_Down) {
                    next = std::min(cur + 1, n_items - 1);
                } else {
                    next = (cur > 0) ? (cur - 1) : 0;
                }
                gtk_single_selection_set_selected(dialog->selection, next);
                gtk_column_view_scroll_to(dialog->column_view, next, nullptr, GTK_LIST_SCROLL_NONE, nullptr);
                return TRUE;
            }
        }
    }

    // Type-anywhere-to-search: if focus wandered off search_entry (e.g. to the list),
    // typing a printable character or BackSpace immediately routes into search_entry.
    if (!dialog_is_widget_or_descendant_focused(GTK_WIDGET(dialog->search_entry)) && mods == 0) {
        if (keyval == GDK_KEY_BackSpace) {
            const char* cur = gtk_editable_get_text(GTK_EDITABLE(dialog->search_entry));
            if (cur && cur[0] != '\0') {
                const char* end = cur + std::strlen(cur);
                const char* prev = g_utf8_prev_char(end);
                std::string next(cur, static_cast<size_t>(prev - cur));
                gtk_editable_set_text(GTK_EDITABLE(dialog->search_entry), next.c_str());
            }
            gtk_widget_grab_focus(GTK_WIDGET(dialog->search_entry));
            gtk_editable_set_position(GTK_EDITABLE(dialog->search_entry), -1);
            return TRUE;
        }

        const gunichar uni = gdk_keyval_to_unicode(keyval);
        const bool is_space_on_button =
            (uni == ' ') &&
            ((dialog->cancel_button && dialog_is_widget_or_descendant_focused(dialog->cancel_button)) ||
             (dialog->fill_button && dialog_is_widget_or_descendant_focused(GTK_WIDGET(dialog->fill_button))));
        if (uni != 0 && !g_unichar_iscntrl(uni) && !is_space_on_button) {
            char utf8[8] = {};
            const int len = g_unichar_to_utf8(uni, utf8);
            if (len > 0) {
                const char* cur = gtk_editable_get_text(GTK_EDITABLE(dialog->search_entry));
                std::string next = cur ? cur : "";
                next.append(utf8, static_cast<size_t>(len));
                gtk_editable_set_text(GTK_EDITABLE(dialog->search_entry), next.c_str());
                gtk_widget_grab_focus(GTK_WIDGET(dialog->search_entry));
                gtk_editable_set_position(GTK_EDITABLE(dialog->search_entry), -1);
                return TRUE;
            }
        }
    }

    return FALSE;
}

static void
column_view_unrealize(GtkWidget* self, gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    g_object_unref(dialog->selection);
    dialog->selection = NULL;
}

static void
column_view_realize(GtkWidget* self, gpointer user_data)
{
    FillPasswordDialog* dialog = APP_FILL_PASSWORD_DIALOG(user_data);
    GListStore* list = g_list_store_new(G_TYPE_OBJECT);

    // will be unreffed in unrealize
    dialog->selection = gtk_single_selection_new(G_LIST_MODEL(list));

    gtk_single_selection_set_autoselect(GTK_SINGLE_SELECTION(dialog->selection), FALSE);

    gtk_column_view_set_model(GTK_COLUMN_VIEW(self), GTK_SELECTION_MODEL(dialog->selection));

    reload_items(dialog);

    {
        GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
        g_signal_connect(factory, "setup", G_CALLBACK(factory_setup_a), NULL);
        g_signal_connect(factory, "bind", G_CALLBACK(factory_bind_a), dialog);
        GtkColumnViewColumn* column = gtk_column_view_column_new(_("Website"), factory);
        defer([column]{ g_object_unref(column); });
        gtk_column_view_column_set_expand(column, TRUE);
        gtk_column_view_append_column(GTK_COLUMN_VIEW(self), column);
    }
    {
        GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
        g_signal_connect(factory, "setup", G_CALLBACK(factory_setup_b), NULL);
        g_signal_connect(factory, "bind", G_CALLBACK(factory_bind_b), dialog);
        GtkColumnViewColumn* column = gtk_column_view_column_new(_("Username"), factory);
        defer([column]{ g_object_unref(column); });
        gtk_column_view_column_set_expand(column, TRUE);
        gtk_column_view_append_column(GTK_COLUMN_VIEW(self), column);
    }

    g_object_bind_property_full(
        dialog->selection, "selected",
        dialog->fill_button, "sensitive",
        G_BINDING_SYNC_CREATE,
        transform_selected_to_sensitive,
        NULL, NULL, NULL
    );
}

static gboolean
focus_search_entry_idle(gpointer user_data)
{
    auto* weak = static_cast<orion::gtk::WeakRefWrapper*>(user_data);
    if (auto strong = weak->lock()) {
        FillPasswordDialog* self = APP_FILL_PASSWORD_DIALOG(strong.get());
        if (self->search_entry && gtk_widget_get_mapped(GTK_WIDGET(self->search_entry))) {
            gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
            gtk_editable_set_position(GTK_EDITABLE(self->search_entry), -1);
        }
    }
    return G_SOURCE_REMOVE;
}

static void
on_fill_password_dialog_map(FillPasswordDialog* self)
{
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
    if (self->search_entry) {
        gtk_widget_grab_focus(GTK_WIDGET(self->search_entry));
        gtk_editable_set_position(GTK_EDITABLE(self->search_entry), -1);
        g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            focus_search_entry_idle,
            new orion::gtk::WeakRefWrapper(self),
            [](gpointer p) { delete static_cast<orion::gtk::WeakRefWrapper*>(p); }
        );
    }
}

static void
fill_password_dialog_dispose(GObject* obj)
{
    FillPasswordDialog* self = APP_FILL_PASSWORD_DIALOG(obj);
    if (self->search_debounce_id != 0) {
        g_source_remove(self->search_debounce_id);
        self->search_debounce_id = 0;
    }
    G_OBJECT_CLASS(fill_password_dialog_parent_class)->dispose(obj);
}

static void
fill_password_dialog_init(FillPasswordDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->list_card_host, GTK_WIDGET(self->list_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    self->cancel_button = cancel_btn;
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_button_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    self->fill_button = CIRRUS_BUTTON(cirrus_button_new(_("Fill"), CK_BUTTON_PRIMARY));
    gtk_widget_set_size_request(GTK_WIDGET(self->fill_button), 88, -1);
    gtk_widget_set_sensitive(GTK_WIDGET(self->fill_button), FALSE);
    g_signal_connect(self->fill_button, "clicked", G_CALLBACK(on_fill_button_clicked), self);
    gtk_box_append(self->footer_box, GTK_WIDGET(self->fill_button));

    // Reparent template sheet_body into pure-GPU CirrusKit sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Fill Password"), body, 560, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    adw_dialog_set_focus(ADW_DIALOG(self), GTK_WIDGET(self->search_entry));

    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_fill_password_dialog_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_ctrl);

    g_signal_connect(self, "map", G_CALLBACK(on_fill_password_dialog_map), NULL);
    g_signal_connect(self->column_view, "realize", G_CALLBACK(column_view_realize), self);
    g_signal_connect(self->column_view, "unrealize", G_CALLBACK(column_view_unrealize), self);
    g_signal_connect(self->column_view, "activate", G_CALLBACK(on_column_view_activate), self);
    g_signal_connect(self->search_entry, "changed", G_CALLBACK(on_search_entry_changed), self);
    g_signal_connect(self->search_entry, "activate", G_CALLBACK(on_search_entry_activate), self);
}

static void
fill_password_dialog_class_init(FillPasswordDialogClass* klass)
{
    G_OBJECT_CLASS(klass)->dispose = fill_password_dialog_dispose;

    gtk_widget_class_set_template_from_resource(GTK_WIDGET_CLASS(klass), GRESOURCE_PREFIX "/src/window/fill_password_dialog.ui");

    gtk_widget_class_bind_template_child(GTK_WIDGET_CLASS(klass), FillPasswordDialog, sheet_body);
    gtk_widget_class_bind_template_child(GTK_WIDGET_CLASS(klass), FillPasswordDialog, list_card_host);
    gtk_widget_class_bind_template_child(GTK_WIDGET_CLASS(klass), FillPasswordDialog, list_card_content);
    gtk_widget_class_bind_template_child(GTK_WIDGET_CLASS(klass), FillPasswordDialog, footer_box);

    gtk_widget_class_bind_template_child(GTK_WIDGET_CLASS(klass), FillPasswordDialog, column_view);
    gtk_widget_class_bind_template_child(GTK_WIDGET_CLASS(klass), FillPasswordDialog, search_entry);
}
