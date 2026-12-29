#define ENABLE_VERBOSE_LOGS 0

#include <gtk/gtk.h>
#include <adwaita.h>
#include <glib/gmacros.h>
#include <fontconfig/fontconfig.h>
#include <pango/pangofc-fontmap.h>

#include <vector>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <chrono>
#include <sys/stat.h>

#include <common/src/log.h>
#include <common/src/defer.h>
#include <common/src/crypto_test.h>
#include <common/src/punycode_test.h>
#include <common/src/string_util.h>
#include <common/src/file_system.h>

#include <core/settings.h>
#include <core/downloader.h>
#include <core/platform/portal_secret/portal_secret.h>
#include <core/platform/polkit/verify_password.h>
#include <core/test/core_api_test.h>

#include <webextensions/webview_factory_host.h>
#include <webextensions/profile_host.h>

#include "app.h"
#include "accel/accel.h"
#include "window/main_window/main_window.h"
#include "window/main_window/orion_window_iface.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"
#include "util/ref_util.h"
#include "data_item/history_columnview_item.h"

#include "util/profile_manager.h"
#include "util/private_windows.h"
#include "util/kagi_service.h"
#include "util/file_util.h"
#include "util/download_cleanup.h"
#include "util/action_util.h"
#include "util/css_util.h"
#include "util/mpris_service.h"

#include "platform/libsecret/libsecret.h"
#include "platform/icp/icp_client.h"
#include "platform/linux_notification_provider.h"
#include "content_block/filter_store.h"
#include "content_block/embedded_filter_lists.h"
#include "window/orion_webview_tabview_widgets/scripts/certificate_warning_scripts.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

static std::shared_ptr<OrionWebviewTabContent> make_shared_content(OrionWebviewTabContent* content)
{
    return std::shared_ptr<OrionWebviewTabContent>(content, [](OrionWebviewTabContent* content){ g_object_unref(content); });
};

// Use anonymous namespace for internal linkage of structs to avoid possible nasty ODR violations
namespace {
    //needs to stay as POD to be usable in _OrionApp struct
    struct Clipboard {
        orion::clipboard_data_type type;
        void* data;
    };

    struct CppWrapper {
        Clipboard clipboard;
        orion::ObserverId use_ctrl_z_to_undo_close_tab_observer;
        orion::ObserverId tabs_change_observer;
        orion::ObserverId theme_change_observer;
        orion::ObserverId theme_tint_change_observer;
        orion::settings::Theme current_theme = orion::settings::Theme::system;
        std::string current_theme_tint;
        orion::ObserverId profile_observer;
        orion::ObserverId downloads_observer;
        orion::ObserverId programmable_buttons_observer;
        std::vector<std::shared_ptr<OrionWebviewTabContent>> shared_tabs_vector;
        std::map<orion::DownloadId, std::variant<std::monostate, std::shared_ptr<orion::Downloader>, orion::gtk::WeakRefWrapper>> downloads;
        std::vector<orion::DownloadId> downloads_to_open;

        // The application owns profile hosts; each host owns its attachment.
        std::map<orion::ProfileId, std::shared_ptr<orion::bridge::ProfileHost>> profile_hosts;
        // Only activated worlds have native factories. Merely attaching a profile
        // must not create private sessions or start filter/Kagi requests.
        std::map<std::pair<orion::ProfileId, orion::PrivateMode>,
            std::shared_ptr<WebExtensions::WebExtensionWebViewFactory>> web_view_factories;
        std::map<orion::ProfileId, std::shared_ptr<orion::KagiService>> kagi_services;

        // Private Window counterparts
        std::map<orion::ProfileId, std::shared_ptr<orion::KagiService>> private_kagi_services;
    
        // Indicators for quitting profile
        std::map<orion::ProfileId, bool> is_profile_quitting;
        std::map<orion::ProfileId, bool> preserve_profile_windows_on_quit;
        std::map<orion::ScriptType, std::string> script_strings;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        std::map<orion::ScriptType, WebKitUserScript*> webkit_user_scripts;
#endif
        std::map<orion::ProfileId, std::pair<size_t, UNIQUE_PTR(ProfileDataHolder, g_object_unref)>> profile_data_holders;

        std::vector<QuitCbItem> quit_callbacks;

        std::string dyslexic_font_base64;

        std::map<std::pair<guint, GdkModifierType>, std::string> bubble_accels;
        std::map<std::pair<guint, GdkModifierType>, std::string> capture_accels;

        std::vector<std::string> pending_startup_args;
        std::vector<std::string> pending_extra_window_uris;
        std::string pending_window_activation_token;
        std::optional<orion::TabId> pending_focus_tab_id;
        std::string pending_focus_activation_token;
        orion::ProfileId default_profile_id = orion::ProfileId{0};
        guint deferred_startup_cleanup_id = 0;
        std::unique_ptr<cirrus::LinuxNotificationProvider> notification_provider;
    };
}

static std::string empty_string = "";

struct _OrionApp
{
	AdwApplication parent;
    bool is_running;
    bool is_quitting = false;
    bool preserve_windows_on_quit = false;

    GtkStringList* icon_theme_string_list;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitUserStyleSheet* reader_mode_font_style_sheet;
    WebKitUserStyleSheet* page_tweaks_content_blockers_hide_style_sheet;
    WebKitUserStyleSheet* page_tweaks_dark_mode_style_sheet;
#endif

    PangoFontMap* reader_mode_font_map;
    GtkStringList* default_fonts_string_list;
    GtkCssProvider* theme_override_provider;

    CppWrapper cpp_data;
};

G_DEFINE_TYPE(OrionApp, orion_app, ADW_TYPE_APPLICATION)

static std::map<orion::ProfileId, std::shared_ptr<orion::KagiService>>*
orion_app_get_kagi_services(OrionApp* self, orion::PrivateMode private_mode)
{
    // Note that we cannot use references here (eg., auto& kagi_services = ...) because they would not be 'reseated'
    // after kagi_services = ..., they would be copied which is not what we need. So we use pointers instead.
    auto kagi_services = &self->cpp_data.kagi_services;

    if (private_mode == orion::PrivateMode::yes) {
        kagi_services = &self->cpp_data.private_kagi_services;
    }

    return kagi_services;
}

static std::shared_ptr<orion::bridge::ProfileWorld>
orion_app_get_profile_world(
    OrionApp* self, orion::ProfileId profile_id,
    orion::PrivateMode private_mode)
{
    auto it = self->cpp_data.profile_hosts.find(profile_id);
    if(it == self->cpp_data.profile_hosts.end()) return nullptr;
    return global_core_api->get_profile_world(profile_id, private_mode).lock();
}

static void
orion_app_install_reader_mode_fonts(FcConfig* config)
{
    const auto fonts_dir = std::filesystem::path(g_get_user_cache_dir()) / APPLICATION_COMMAND / "fonts";
    if (g_mkdir_with_parents(fonts_dir.c_str(), 0700) != 0)
    {
        orion::log_error("Failed to create font directory: %s", fonts_dir.c_str());
        return;
    }

    static constexpr const char* k_reader_mode_fonts[] = {
        "fonts/OpenDyslexic3-Regular.ttf",
        "fonts/Charter-Bold-Italic.otf",
        "fonts/Charter-Bold.otf",
        "fonts/Charter-Italic.otf",
        "fonts/Charter-Regular.otf",
        "fonts/Gelasio-Italic-VariableFont_wght.ttf",
        "fonts/Gelasio-VariableFont_wght.ttf",
        "fonts/LiberationSerif-BoldItalic.ttf",
        "fonts/LiberationSerif-Bold.ttf",
        "fonts/LiberationSerif-Italic.ttf",
        "fonts/LiberationSerif-Regular.ttf",
        "fonts/Merriweather-Italic-VariableFont_opsz,wdth,wght.ttf",
        "fonts/Merriweather-VariableFont_opsz,wdth,wght.ttf",
        "fonts/texgyrepagella-bolditalic.otf",
        "fonts/texgyrepagella-bold.otf",
        "fonts/texgyrepagella-italic.otf",
        "fonts/texgyrepagella-regular.otf",
        "fonts/Vollkorn-Italic-VariableFont_wght.ttf",
        "fonts/Vollkorn-VariableFont_wght.ttf",
    };

    for (const char* resource_rel : k_reader_mode_fonts)
    {
        const auto resource_path = std::filesystem::path(GRESOURCE_PREFIX) / resource_rel;
        gsize expected_size = 0;
        GError* err = NULL;
        if (!g_resources_get_info(resource_path.c_str(), G_RESOURCE_LOOKUP_FLAGS_NONE, &expected_size, NULL, &err))
        {
            orion::log_error(
                "Failed to query font resource '%s': %s",
                resource_path.c_str(),
                err ? err->message : "unknown error");
            g_clear_error(&err);
            continue;
        }

        const auto dest_path = orion::get_cache_directory_path(APPLICATION_COMMAND, {resource_rel});
        struct stat st{};
        const bool up_to_date =
            stat(dest_path.c_str(), &st) == 0
            && S_ISREG(st.st_mode)
            && st.st_size >= 0
            && static_cast<gsize>(st.st_size) == expected_size;

        if (!up_to_date)
        {
            GBytes* bytes = g_resources_lookup_data(resource_path.c_str(), G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
            if (!bytes)
            {
                orion::log_error(
                    "Failed to load font resource '%s': %s",
                    resource_path.c_str(),
                    err ? err->message : "unknown error");
                g_clear_error(&err);
                continue;
            }
            defer([bytes]{ g_bytes_unref(bytes); });

            GFile* file = g_file_new_for_path(dest_path.c_str());
            defer([file]{ g_object_unref(file); });
            if (!orion::write_file_if_needed(file, bytes, NULL, &err))
            {
                orion::log_error(
                    "Failed to extract custom font '%s': %s",
                    dest_path.c_str(),
                    err ? err->message : "unknown error");
                g_clear_error(&err);
                continue;
            }
        }

        FcConfigAppFontAddFile(config, reinterpret_cast<const FcChar8*>(dest_path.c_str()));
    }
}

static void
orion_app_init_default_fonts_string_list(OrionApp* self)
{
    PangoFontMap* map = pango_cairo_font_map_get_default();
    int n_families = 0;
    PangoFontFamily** font_families_list = NULL;
    pango_font_map_list_families(map, &font_families_list, &n_families);

    defer([font_families_list]{ g_free(font_families_list); });

    std::vector<const char*> font_family_names;
    font_family_names.reserve(static_cast<size_t>(std::max(0, n_families)) + 2);
    font_family_names.push_back(DEFAULT_FONT_FAMILY_NAME);
    for (int i = 0; i < n_families; i++)
    {
        const char* name = pango_font_family_get_name(font_families_list[i]);
        font_family_names.push_back(name);
    }

    std::sort(font_family_names.begin() + 1, font_family_names.end(), [](const char* a, const char* b){
        return g_utf8_collate(a, b) < 0;
    });

    font_family_names.push_back(NULL);

    self->default_fonts_string_list = gtk_string_list_new(font_family_names.data());
}

PangoFontMap*
orion_app_get_reader_mode_font_map()
{
    OrionApp* self = ORION_APP(g_application_get_default());
    if (!self->reader_mode_font_map)
    {
        PangoFontMap* map = pango_cairo_font_map_new();
        FcConfig* config = FcInitLoadConfigAndFonts();
        if (config)
        {
            orion_app_install_reader_mode_fonts(config);
            pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(map), config);
            FcConfigDestroy(config);
        }
        self->reader_mode_font_map = map;
    }
    return self->reader_mode_font_map;
}

GtkStringList*
orion_app_get_default_fonts_string_list()
{
    OrionApp* self = ORION_APP(g_application_get_default());
    if (!self->default_fonts_string_list)
    {
        orion_app_init_default_fonts_string_list(self);
    }
    return self->default_fonts_string_list;
}

PangoAttrList*
get_font_attributes_for_string_list_item(GtkListItem* item, const gchar* name)
{
    if(!name) return NULL;

    if(0 == g_strcmp0(name, DEFAULT_FONT_FAMILY_NAME)) return NULL;

    PangoAttrList* list = pango_attr_list_new();

    PangoFontDescription* desc = pango_font_description_new();
    pango_font_description_set_family(desc, name);
    defer([desc]{ pango_font_description_free(desc); });

    PangoAttribute* attribute = pango_attr_font_desc_new(desc);
    pango_attr_list_insert(list, attribute);

    return list;
}

gchar*
get_font_label_for_string_list_item(GtkListItem* item, const gchar* name)
{
    if(!name) return NULL;

    if(0 == g_strcmp0(name, DEFAULT_FONT_FAMILY_NAME)) return g_strdup(DEFAULT_FONT_LABEL);

    return g_strdup(name);
}

std::string&
orion_app_get_script_string(orion::ScriptType type)
{
    OrionApp* self = ORION_APP(g_application_get_default());

    auto& scripts = self->cpp_data.script_strings;
    if(!scripts.contains(type))
    {
        switch(type)
        {
            case orion::ScriptType::readability_js:
                {
                    GError* err = NULL;
                    GBytes* bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/scripts/readability.js",
                        G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
                    if(err)
                    {
                        orion::log_error("%s", err->message);
                        g_error_free(err);
                        return empty_string;
                    }

                    defer([bytes]{ g_bytes_unref(bytes); });

                    gsize len = 0;
                    const char* c_str = static_cast<const char*>(g_bytes_get_data(bytes, &len));
                    scripts.emplace(type, std::string(c_str, len));
                }
                break;
            case orion::ScriptType::auto_reader:
                {
                    GError* err = NULL;
                    GBytes* bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/scripts/auto_reader.js",
                        G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
                    if(err)
                    {
                        orion::log_error("%s", err->message);
                        g_error_free(err);
                        return empty_string;
                    }

                    defer([bytes]{ g_bytes_unref(bytes); });

                    gsize len = 0;
                    const char* c_str = static_cast<const char*>(g_bytes_get_data(bytes, &len));
                    std::string_view script_string_view(c_str, len);

                    orion::str::PlaceholderMap placeholder_map = {
                        {"READABILITY-SCRIPT", std::string(orion_app_get_script_string(orion::ScriptType::readability_js))}
                    };

                    scripts.emplace(type, orion::str::parse_string_prepend_append_and_replace_placeholders(
                            script_string_view, "", "", placeholder_map, false
                        ));
                }
                break;
            case orion::ScriptType::element_picker:
                {
                    GError* err = NULL;
                    GBytes* bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/scripts/element_picker.js",
                        G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
                    if(err)
                    {
                        orion::log_error("%s", err->message);
                        g_error_free(err);
                        return empty_string;
                    }

                    defer([bytes]{ g_bytes_unref(bytes); });

                    gsize len = 0;
                    const char* c_str = static_cast<const char*>(g_bytes_get_data(bytes, &len));

                    scripts.emplace(type, std::string(c_str, len));
                }
                break;
            case orion::ScriptType::certificate_warning:
                {   
                    scripts.emplace(type, orion::gtk::get_certificate_warning_script());
                }
                break;
        }
    }
    if(!scripts.contains(type))
    {
        orion::log_error("orion_app_get_script_string(): got invalid type");
        return empty_string;
    }
    return scripts.at(type);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
WebKitUserScript*
orion_app_get_script(orion::ScriptType type)
{
    OrionApp* self = ORION_APP(g_application_get_default());

    auto& scripts = self->cpp_data.webkit_user_scripts;
    if(!scripts.contains(type))
    {
        switch(type)
        {
            case orion::ScriptType::readability_js:
                {
                    std::string& script_string = orion_app_get_script_string(type);
                    WebKitUserScript* script = webkit_user_script_new_for_world(script_string.c_str(),
                        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                        READABILITY_SCRIPT_WORLD, NULL, NULL);
                    scripts.emplace(std::make_pair(type, script));
                }
                break;
            case orion::ScriptType::auto_reader:
                {
                    std::string& script_string = orion_app_get_script_string(type);
                    WebKitUserScript* script = webkit_user_script_new_for_world(script_string.c_str(),
                        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
                        READABILITY_SCRIPT_WORLD, NULL, NULL);
                    scripts.emplace(std::make_pair(type, script));
                }
                break;
            case orion::ScriptType::element_picker:
                {
                    std::string& script_string = orion_app_get_script_string(type);
                    WebKitUserScript* script = webkit_user_script_new_for_world(script_string.c_str(),
                        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END,
                        READABILITY_SCRIPT_WORLD, NULL, NULL);
                    scripts.emplace(std::make_pair(type, script));
                }
                break;
            case orion::ScriptType::certificate_warning:
                {
                    std::string& script_string = orion_app_get_script_string(type);
                    // World name must be NULL, ie., explicitly visible from all pages (same on Mac)
                    WebKitUserScript* script = webkit_user_script_new(
                        script_string.c_str(), // source
                        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, // injected_frames
                        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END, // injection_time
                        NULL, // allow_list
                        NULL); // block_list
                    scripts.emplace(std::make_pair(type, script));
                }
                break;
        }
    }
    if(!scripts.contains(type))
    {
        orion::log_error("orion_app_get_script(): got invalid type");
        return NULL;
    }
    return scripts.at(type);
}

WebKitUserStyleSheet*
orion_app_get_reader_mode_font_style_sheet()
{
    OrionApp* self = ORION_APP(g_application_get_default());
    if(!self->reader_mode_font_style_sheet)
    {
        GError* err = NULL;
        std::string data = "";

        GBytes* bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/css/reader_mode_fonts.css", G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
        defer([bytes]{ if (bytes) g_bytes_unref(bytes); });
        if(err)
        {
            orion::log_error("%s", err->message);
            g_error_free(err);
        }
        else if(bytes)
        {
            gsize len = 0;
            const char* bytes_data = static_cast<const char*>(g_bytes_get_data(bytes, &len));
            data = std::string(bytes_data, len);
        }

        //orion::log_debug("%s", data.c_str());
        self->reader_mode_font_style_sheet = webkit_user_style_sheet_new(
            data.c_str(),
            WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
            WEBKIT_USER_STYLE_LEVEL_USER,
            NULL,
            NULL
        );
    }
    return self->reader_mode_font_style_sheet;
}
#endif

std::string
orion_app_get_dyslexic_font_base64()
{
    OrionApp* self = ORION_APP(g_application_get_default());

    if(self->cpp_data.dyslexic_font_base64.length() == 0)
    {
        GError* err = NULL;
        GBytes* dyslexic_font_bytes = g_resources_lookup_data(GRESOURCE_PREFIX "/fonts/OpenDyslexic3-Regular.ttf", G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
        if(err)
        {
            orion::log_error("%s", err->message);
            g_error_free(err);
            return "";
        }
        defer([dyslexic_font_bytes]{ g_bytes_unref(dyslexic_font_bytes); });

        size_t len = 0;
        const guchar* data = static_cast<const guchar*>(g_bytes_get_data(dyslexic_font_bytes, &len));

        gchar* encoded_c_str = g_base64_encode(data, len);
        if (!encoded_c_str) {
            return "";
        }
        defer([encoded_c_str]{ g_free(encoded_c_str); });

        //integer division with this + 2 is the same as calling ceil on floating point math
        size_t base64_len = ((len + 2) / 3) * 4;
        self->cpp_data.dyslexic_font_base64 = std::string(encoded_c_str, base64_len);
    }
    return self->cpp_data.dyslexic_font_base64;
}

std::shared_ptr<orion::bridge::ProfileHost>
orion_app_get_or_create_profile_host(orion::ProfileId profile_id)
{
    OrionApp* self = ORION_APP(g_application_get_default());
    auto [it, inserted] = self->cpp_data.profile_hosts.try_emplace(profile_id);
    if(inserted) {
        it->second = orion::create_app_profile_host(
            *global_core_api, profile_id);
    }
    return it->second;
}

std::weak_ptr<WebExtensions::WebExtensionWebViewFactory>
orion_app_get_web_view_factory(orion::bridge::ProfileWorld& world)
{
    auto* app = ORION_APP(g_application_get_default());
    auto it = app->cpp_data.web_view_factories.find(
        {world.profile_id(), world.private_mode()});
    if(it == app->cpp_data.web_view_factories.end()) return {};
    // A callback from a retired world must not resolve a replacement factory.
    if(it->second->parent_world().lock().get() != &world) return {};
    return it->second;
}

std::weak_ptr<orion::bridge::ProfileWorld>
orion_app_activate_profile_world(
    orion::ProfileId profile_id, orion::PrivateMode private_mode)
{
    orion_app_get_or_create_profile_host(profile_id);
    auto world = global_core_api->get_profile_world(profile_id, private_mode).lock();
    assert(world);
    auto* app = ORION_APP(g_application_get_default());
    auto key = std::make_pair(profile_id, private_mode);
    if(!app->cpp_data.web_view_factories.contains(key)) {
        auto bridge = world->web_view_factory_bridge().lock();
        assert(bridge);
        auto factory = WebExtensions::WebExtensionWebViewFactory::create(*bridge);
        app->cpp_data.web_view_factories.emplace(key, std::move(factory));
    }
    world->initialize();
    return world;
}

std::shared_ptr<orion::KagiService>
orion_app_get_or_create_kagi_service(
    orion::bridge::ProfileWorld& profile_world)
{
    // Service creation is part of world activation, never profile attachment.
    if(!profile_world.runtime() || orion_app_get_web_view_factory(profile_world).expired()) {
        return nullptr;
    }
    OrionApp* self = ORION_APP(g_application_get_default());
    const auto profile_id = profile_world.profile_id();
    const auto private_mode = profile_world.private_mode();

    auto kagi_services = orion_app_get_kagi_services(self, private_mode);

    auto it = kagi_services->find(profile_id);
    if (it != kagi_services->end()) {
        std::shared_ptr<orion::KagiService> kagi_service = it->second;
        if (kagi_service) {
            return kagi_service;
        }
        kagi_services->erase(it);
    }
    auto kagi_service = orion::KagiService::create(profile_world);
    (*kagi_services)[profile_id] = kagi_service;
    return kagi_service;
}

bool
orion_app_is_running(OrionApp* app)
{
    return app->is_running;
}

bool
orion_app_is_quitting(OrionApp* app)
{
    return app->is_quitting;
}

bool
orion_app_preserve_windows_on_quit(OrionApp* app)
{
    return app->preserve_windows_on_quit;
}

void
orion_app_cleanup_profile_resources(
    OrionApp* app, orion::ProfileId profile_id, std::vector<orion::PrivateMode> private_modes)
{
    auto profile_host_it = app->cpp_data.profile_hosts.find(profile_id);
    auto profile_host = profile_host_it != app->cpp_data.profile_hosts.end()
        ? profile_host_it->second
        : nullptr;

    for (orion::PrivateMode private_mode : private_modes) {
        auto kagi_services = orion_app_get_kagi_services(app, private_mode);
        
        if (kagi_services->contains(profile_id)) {
            orion::log_verbose(
                "orion_app_cleanup_profile_resources: removing kagi service for profile_id=%lld private=%d",
                profile_id.value, static_cast<int>(private_mode));
            kagi_services->erase(profile_id);
        }

        if(profile_host) {
            if(auto profile_world = global_core_api
                ->get_profile_world(profile_id, private_mode).lock()) {
                profile_world->cleanup();
            }
            app->cpp_data.web_view_factories.erase({profile_id, private_mode});
        }
    }

    bool profile_host_has_resources = false;
    if(profile_host) {
        for(orion::PrivateMode private_mode
            : {orion::PrivateMode::no, orion::PrivateMode::yes}) {
            auto profile_world = global_core_api
                ->get_profile_world(profile_id, private_mode).lock();
            if(profile_world
                && (profile_world->runtime()
                    || orion_app_get_web_view_factory(*profile_world).lock())) {
                profile_host_has_resources = true;
                break;
            }
        }
    }

    if(profile_host && !profile_host_has_resources
        && app->cpp_data.profile_hosts.erase(profile_id)) {
        orion::log_verbose(
            "orion_app_cleanup_profile_resources: removed profile host for profile_id=%lld",
            profile_id.value);
    }

    // Should these be erased here? Ignoring private mode?
    app->cpp_data.is_profile_quitting.erase(profile_id);
    app->cpp_data.preserve_profile_windows_on_quit.erase(profile_id);
}

void
orion_app_wait_for_profile_async_ops(
    OrionApp* self, orion::ProfileId profile_id, std::vector<orion::PrivateMode> private_modes, orion::Fn ready_cb)
{   
    std::shared_ptr<size_t> pending_ops = std::make_shared<size_t>(0);
    
    for (orion::PrivateMode private_mode : private_modes) {
        auto kagi_services = orion_app_get_kagi_services(self, private_mode);

        // Check kagi service
        if (kagi_services->contains(profile_id)) {
            (*pending_ops)++;
        }
    
        // Check webview factory
        auto profile_world = orion_app_get_profile_world(
            self, profile_id, private_mode);
        if(profile_world && orion_app_get_web_view_factory(*profile_world).lock()) {
            (*pending_ops)++;
        }
    }
    
    if (*pending_ops == 0) {
        ready_cb(); // this should probably be dispatched asynchronously instead to avoid certain issues
        return;
    }
    
    auto complete_cb = [pending_ops, ready_cb]{
        if ((--(*pending_ops)) == 0) {
            ready_cb();
        }
    };

    for (orion::PrivateMode private_mode : private_modes) {
        auto kagi_services = orion_app_get_kagi_services(self, private_mode);

        if (kagi_services->contains(profile_id)) {
            (*kagi_services)[profile_id]->cancel_all_operations(complete_cb);
        }
        
        auto profile_world = orion_app_get_profile_world(
            self, profile_id, private_mode);
        if(auto webview_factory = profile_world
                ? orion_app_get_web_view_factory(*profile_world).lock()
                : nullptr) {
            orion::contentblock::cancel_all_content_filter_store_ops(
                webview_factory.get(),
                complete_cb
            );
        }
    }
}

static void
orion_app_check_finalization()
{
    orion::check_observers(global_core_api->bookmarks_change(), "bookmark");
    orion::check_observers(global_core_api->bookmark_folders_change(), "bookmark folder");
    orion::check_observers(global_core_api->reading_list_entries_change(), "reading list entry");
    orion::check_observers(global_core_api->history_entries_change(), "history entry");
    orion::check_observers(global_core_api->history_entry_days_change(), "history entry day");
    orion::check_observers(global_core_api->profiles_change(), "profile");
    orion::check_observers(global_core_api->windows_change(), "window");
    orion::check_observers(global_core_api->tabs_change(), "tab");
    orion::check_observers(global_core_api->settings_change(), "setting");
    orion::check_observers(global_core_api->single_setting_change(), "single setting");
    orion::check_observers(global_core_api->extensions_change(), "extension");
    orion::check_observers(global_core_api->tab_back_forward_list_entries_change(), "tab back/forward list entry");
    orion::check_observers(global_core_api->ui_windows_change(), "UI window");
    orion::check_observers(global_core_api->recently_closed_tabs_change(), "recently closed tab");
    orion::check_observers(global_core_api->password_items_change(), "password item");
    orion::check_observers(global_core_api->filter_lists_change(), "filter list");
    orion::check_observers(
        orion::contentblock::filter_lists_sync_change(), "filter list sync");

    if (global_history_columnview_item_count > 0) {
        orion::log_warning("warning: remaining history columnview items (never finalized): %d",
            global_history_columnview_item_count
        );
    }

    if (!global_core_api->get_registered_ui_window_ids().empty()) {
        orion::log_warning("warning: remaining registered UI window ids: %zu",
            global_core_api->get_registered_ui_window_ids().size()
        );
    }

    if (global_core_api->get_ui_window_ref_count() != 0) {
        orion::log_warning("warning: UI window ref count is not zero: %zu",
            global_core_api->get_ui_window_ref_count()
        );
    }
}

static void
orion_app_clear_observers(OrionApp* self)
{
    global_core_api->single_setting_change().clear_observer(&self->cpp_data.use_ctrl_z_to_undo_close_tab_observer);
    global_core_api->tabs_change().clear_observer(&self->cpp_data.tabs_change_observer);
    global_core_api->single_setting_change().clear_observer(&self->cpp_data.theme_change_observer);
    global_core_api->profiles_change().clear_observer(&self->cpp_data.profile_observer);
    global_core_api->downloads_change().clear_observer(&self->cpp_data.downloads_observer);
    global_core_api->programmable_buttons_change().clear_observer(&self->cpp_data.programmable_buttons_observer);
}

static void
orion_app_quit_internal(OrionApp* self)
{
    orion::log_verbose("orion_app_quit_internal");

    orion_app_clear_observers(self);

    orion::profile::close_all();

    self->cpp_data.kagi_services.clear();

    self->cpp_data.private_kagi_services.clear();
    self->cpp_data.web_view_factories.clear();
    self->cpp_data.profile_hosts.clear();

    self->is_running = false;

    for(auto& s : self->cpp_data.shared_tabs_vector)
    {
        OrionWebviewTabContent* content = s.get();
        uint ref_count = G_OBJECT(s.get())->ref_count;
        if(ref_count > 1)
        {
            orion::log_error("tab with id %ld not getting destroyed together with app object, remaining ref count %u",
                orion_webview_tab_content_get_id(content).value, ref_count-1);
        }
    }
    self->cpp_data.shared_tabs_vector.clear();

    // We have to store the iteration callback and user data before quitting the run loop,
    // because the run loop will be destroyed and the callback will no longer be valid.
    auto iteration_cb = global_core_api->get_iteration();
    auto iteration_user_data = global_core_api->get_iteration_user_data();

    VERIFY_LOG(global_core_api->request_stop_run_loop([self, iteration_cb, iteration_user_data] {
        // Do not call global_core_api here, its iternal run loop is already stopped
        // and destroyed.
        orion_app_check_finalization();
        orion::log_verbose("orion_app_quit() called, quitting application");
        g_application_quit(G_APPLICATION(self));
        if (iteration_cb) {
            iteration_cb(iteration_user_data); // call the iteration callback one last time
        }
    }));
}

static void
orion_app_wait_for_kagi_service_to_quit(orion::ErrorFn ready_cb)
{
    OrionApp* app = ORION_APP(g_application_get_default());

    std::shared_ptr<int32_t> pending_services = std::make_shared<int>(
        app->cpp_data.kagi_services.size() + app->cpp_data.private_kagi_services.size());

    if (*pending_services == 0) {
        // No kagi services, we can quit immediately
        ready_cb(orion::Error::ok());
        return;
    }

    orion::log_verbose(
        "orion_app_wait_for_kagi_service_to_quit: waiting for kagi services to be ready to quit: kagi_services=%d",
        *pending_services
    );

    for (orion::PrivateMode private_mode : {orion::PrivateMode::no, orion::PrivateMode::yes}) {
        auto kagi_services = orion_app_get_kagi_services(app, private_mode);

        for (auto [profile_id, kagi_service] : *kagi_services) {
            // Send request to all remaining kagi services to cancel their pending
            // operations if any
            kagi_service->cancel_all_operations([pending_services,ready_cb=ready_cb]{
                (*pending_services)--;
                if (*pending_services <= 0) {
                    // All kagi services have signaled that they are ready to quit, we can call
                    // the internal quit function now. It is guaranteed that we are not called synchronously
                    // so we avoid issues with runtime lifetime
                    ready_cb(orion::Error::ok());
                }
            });
        }
    }
}

static void
orion_app_wait_for_factories_to_quit(orion::ErrorFn ready_cb)
{
    OrionApp* app = ORION_APP(g_application_get_default());

    std::shared_ptr<int32_t> pending_factories = std::make_shared<int>(0);
    for(const auto& profile_host_entry : app->cpp_data.profile_hosts) {
        const auto profile_id = profile_host_entry.first;
        for(orion::PrivateMode private_mode
            : {orion::PrivateMode::no, orion::PrivateMode::yes}) {
            auto world = global_core_api
                ->get_profile_world(profile_id, private_mode).lock();
            if(!world || !orion_app_get_web_view_factory(*world).lock()) continue;
            ++*pending_factories;
        }
    }

    if (*pending_factories == 0) {
        // No webview factories, we can quit immediately
        ready_cb(orion::Error::ok());
        return;
    }

    orion::log_verbose(
        "orion_app_wait_for_factories_to_quit: waiting for content filter stores to be ready to quit: webview_factories=%d",
        *pending_factories
    );

    for (orion::PrivateMode private_mode : {orion::PrivateMode::no, orion::PrivateMode::yes}) {
        for(const auto& profile_host_entry : app->cpp_data.profile_hosts) {
            const auto profile_id = profile_host_entry.first;
            auto world = global_core_api
                ->get_profile_world(profile_id, private_mode).lock();
            if(!world) continue;
            auto webview_factory = orion_app_get_web_view_factory(*world).lock();
            if(!webview_factory) continue;
            // Send request to all remaining content filter stores to cancel their pending
            // operations (save, load etc.) if any
            orion::contentblock::cancel_all_content_filter_store_ops(webview_factory.get(),
            [pending_factories,ready_cb=ready_cb]{
                (*pending_factories)--;
                
                orion::log_verbose(
                    "orion_app_wait_for_factories_to_quit: factory cancelled, pending factories: %d",
                    *pending_factories
                );

                if (*pending_factories <= 0) {
                    // All content filter stores have signaled that they are ready to quit, we can call
                    // the internal quit function now. It is guaranteed that we are not called synchronously
                    // so we avoid issues with runtime lifetime
                    ready_cb(orion::Error::ok());
                }
            });
        }
    }
}

static bool
app_opens_with_restored_session(orion::settings::AppOpensWith app_opens_with)
{
    switch (app_opens_with) {
        case orion::settings::AppOpensWith::all_windows_from_last_session:
        case orion::settings::AppOpensWith::all_non_private_windows_from_last_session:
            return true;
        case orion::settings::AppOpensWith::new_window:
        case orion::settings::AppOpensWith::new_private_window:
        case orion::settings::AppOpensWith::not_set:
        default:
            return false;
    }
}

// Asynchronously perform the given functions for each profile id, and call done_cb when all functions have completed
static void
orion_app_for_each_profile(
    const std::vector<std::function<void(orion::ProfileId, orion::ErrorFn)>>& foreach_fns, orion::ErrorFn done_cb)
{
    global_core_api->get_profile_ids(
    [foreach_fns=std::move(foreach_fns),done_cb=std::move(done_cb)](orion::GetProfileIdsReply reply){
        VERIFY_LOG_OR_DONE_CB(reply.err, done_cb);

        std::vector<orion::Cb<orion::Cb<orion::Error>>> fns;

        for (orion::ProfileId id : reply.ids) {
            for (auto& foreach_fn : foreach_fns) {
                fns.push_back([id,foreach_fn=std::move(foreach_fn)](orion::Cb<orion::Error> cb){
                    foreach_fn(id, [id,cb=std::move(cb)](orion::Error err){
                        cb(err);
                    });
                });
            }
        }

        global_core_api->when_all(fns, done_cb);
    });
}

// Called when the application is quitting and starting
static std::vector<std::function<void(orion::ProfileId, orion::ErrorFn)>>
orion_app_get_profile_fns_for_quit_and_start(bool is_starting)
{
    std::vector<std::function<void(orion::ProfileId, orion::ErrorFn)>> profile_fns{
        // Add more async operations that should be performed for each profile if needed
        [is_starting](orion::ProfileId profile_id, orion::ErrorFn done_cb){
            auto trigger = is_starting
                ? orion::CleanupDownloadsTrigger::on_startup
                : orion::CleanupDownloadsTrigger::on_quit;
            orion::cleanup_downloads(profile_id, trigger, std::move(done_cb));
        },
        // Delete all backend private data of each profile. This is a safety measure that should
        // only be needed when the app was not closed gracefully.
        [](orion::ProfileId profile_id, orion::ErrorFn done_cb){
            orion::profile::cleanup_private_data(profile_id, std::move(done_cb));
        },
    };

    return profile_fns;
}

// This is called when Quit Orion action is triggered, or when the application is closed by closing the last main window
void
orion_app_quit()
{
    OrionApp* app = ORION_APP(g_application_get_default());

    if (app->is_quitting) {
        orion::log_info("orion_app_quit: called while already quitting, ignoring another request");
        return;
    }

    app->is_quitting = true;

    auto continue_quit = [app](bool preserve_windows_on_quit){
        app->preserve_windows_on_quit = preserve_windows_on_quit;

        // Close all remaining main windows one by one
        std::vector<orion::UiWindowId> ids = global_core_api->get_registered_ui_window_ids();
        orion::log_verbose("registered main windows: %zu", ids.size());
        for (orion::UiWindowId id : ids) {
            gtk_window_close(GTK_WINDOW(id.value));
            // Do not unregister the UI window here, it is done automatically in main_window_finalize
        }

        // orion_app_quit_internal must be called only after all global_core_api reply callbacks
        // had been called because they might never be called otherwise
        auto api_callbacks_finished_cb = [app]{
            // Add more async operation managers here if needed
            orion_app_register_quit_callback(
                app, {"orion_app_wait_for_factories_to_quit", orion_app_wait_for_factories_to_quit}
            );
            orion_app_register_quit_callback(
                app, {"orion_app_wait_for_kagi_service_to_quit", orion_app_wait_for_kagi_service_to_quit}
            );

            std::shared_ptr<size_t> pending_funcs = std::make_shared<size_t>(app->cpp_data.quit_callbacks.size());

            orion::log_verbose(
                "orion_app_quit: waiting for %zu quit callbacks to finish",
                *pending_funcs
            );

            for (auto& item : app->cpp_data.quit_callbacks) {
                item.cb([pending_funcs,item](orion::Error err){
                    --(*pending_funcs);
                    orion::log_verbose(
                        "orion_app_quit: quit callback '%s' finished, remaining pending callbacks: %zu",
                        item.name.c_str(), *pending_funcs
                    );
                    if (*pending_funcs == 0) {
                        global_core_api->async([]{
                            orion_app_quit_internal(ORION_APP(g_application_get_default()));
                        });
                    }
                });
            }
        };

        if (preserve_windows_on_quit) {
            // In restore-session modes, keep backend windows and tab groups so startup can reopen them.
            api_callbacks_finished_cb();
            return;
        }

        // Delete all remaining tab groups in the backend that are not associated with any main window.
        global_core_api->get_profile_ids([=](orion::GetProfileIdsReply reply){
            VERIFY_LOG(reply.err);

            if (reply.ids.empty()) {
                api_callbacks_finished_cb();
                return;
            }

            std::shared_ptr<size_t> remaining_profiles = std::make_shared<size_t>(reply.ids.size());

            for (orion::ProfileId profile_id : reply.ids) {
                global_core_api->get_window_ids({.profile_id=profile_id}, [=](orion::GetWindowIdsReply reply){
                    VERIFY_LOG(reply.err);

                    if (reply.ids.empty()) {
                        if ((--(*remaining_profiles)) <= 0) {
                            api_callbacks_finished_cb();
                        }
                        return;
                    }

                    global_core_api->get_windows(reply.ids, [=](orion::GetWindowsReply reply){
                        VERIFY_LOG(reply.err);
                        std::vector<orion::WindowId> ids_to_delete;
                        for (const orion::WindowDto& window : reply.windows) {
                            if (window.is_tab_group) {
                                ids_to_delete.push_back(window.id);
                            }
                        }
                        if (!ids_to_delete.empty()) {
                            orion::log_debug("orion_app_quit: deleting remaining tab groups in the backend: %zu", ids_to_delete.size());
                            global_core_api->delete_windows(ids_to_delete, [=](orion::Error err){
                                VERIFY_LOG(err);
                                if ((--(*remaining_profiles)) <= 0) {
                                    api_callbacks_finished_cb();
                                }
                            });
                        } else {
                            if ((--(*remaining_profiles)) <= 0) {
                                api_callbacks_finished_cb();
                            }
                        }
                    });
                });
            }
        });
    };

    orion_app_for_each_profile(orion_app_get_profile_fns_for_quit_and_start(false),
    [continue_quit=std::move(continue_quit)](orion::Error err){
        VERIFY_LOG(err);

        global_core_api->get_default_profile_id([continue_quit](orion::GetDefaultProfileIdReply profile_reply){
            VERIFY_LOG(profile_reply.err);
            if (!profile_reply.profile_id.value) {
                continue_quit(false);
                return;
            }

            global_core_api->get_setting(profile_reply.profile_id, orion::settings::general::app_opens_with,
                [continue_quit](orion::GetSettingReply<orion::settings::AppOpensWith> setting_reply){
                    VERIFY_LOG(setting_reply.err);
                    continue_quit(app_opens_with_restored_session(setting_reply.value));
                }
            );
        });
    });
}

void
orion_app_register_quit_callback(OrionApp* self, QuitCbItem item)
{
    self->cpp_data.quit_callbacks.push_back(item);

    orion::log_verbose(
        "orion_app_register_quit_callback: registered quit callback '%s' (total now: %zu)",
        item.name.c_str(), self->cpp_data.quit_callbacks.size()
    );
}

orion::clipboard_data_type
orion_app_get_clipboard_data_type(OrionApp* app)
{
    g_return_val_if_fail(ORION_IS_APP(app), orion::clipboard_data_type::no_data);
    return app->cpp_data.clipboard.type;
}

const void*
orion_app_get_clipboard_data(OrionApp* app)
{
    g_return_val_if_fail(ORION_IS_APP(app), NULL);
    return app->cpp_data.clipboard.data;
}

void*
orion_app_take_clipboard_data(OrionApp* app)
{
    g_return_val_if_fail(ORION_IS_APP(app), NULL);
    app->cpp_data.clipboard.type = orion::clipboard_data_type::no_data;
    return g_steal_pointer(&(app->cpp_data.clipboard.data));
}

static void
orion_app_clear_clipboard(OrionApp* app)
{
    if(app->cpp_data.clipboard.data)
    {
        switch(app->cpp_data.clipboard.type)
        {
            case orion::clipboard_data_type::no_data: 
                orion::log_debug("programming error: app->cpp_data.clipboard.data was set while type was orion::clipboard_data_type::no_data");
                app->cpp_data.clipboard.data = NULL;
                break;
            case orion::clipboard_data_type::bookmarks_copy_query:
                delete static_cast<orion::CopyBookmarksQuery*>(app->cpp_data.clipboard.data);
                app->cpp_data.clipboard.data = NULL;
                break;
        }
    }
}

void
orion_app_set_clipboard_data(OrionApp* app, void* data, orion::clipboard_data_type type)
{
    g_return_if_fail(ORION_IS_APP(app));
    orion_app_clear_clipboard(app);
    app->cpp_data.clipboard.data = data;
    app->cpp_data.clipboard.type = type;

}

OrionWebviewTabContent*
orion_app_get_shared_tab(OrionApp* app, orion::TabId tab_id)
{
    auto it = std::find_if(app->cpp_data.shared_tabs_vector.begin(), app->cpp_data.shared_tabs_vector.end(),
        [tab_id](std::shared_ptr<OrionWebviewTabContent> ptr){ return tab_id == orion_webview_tab_content_get_id(ORION_WEBVIEW_TAB_CONTENT(ptr.get())); });
    if(it != app->cpp_data.shared_tabs_vector.end())
    {
        return ORION_WEBVIEW_TAB_CONTENT(it->get());
    }
    else
    {
        //orion::log_debug("id not found: %ld", tab_id.value);
        return NULL;
    }
}

void
orion_app_add_shared_pinned_tab(OrionApp* app, OrionWebviewTabContent* content)
{
    //orion::log_debug("adding id: %ld", orion_webview_tab_content_get_id(content).value);
    auto it = std::find_if(app->cpp_data.shared_tabs_vector.cbegin(), app->cpp_data.shared_tabs_vector.cend(),
        [tab_id = orion_webview_tab_content_get_id(content)](std::shared_ptr<OrionWebviewTabContent> ptr){ return tab_id == orion_webview_tab_content_get_id(ORION_WEBVIEW_TAB_CONTENT(ptr.get())); });
    if(it == app->cpp_data.shared_tabs_vector.cend())
    {
        //orion::log_debug("added id: %ld", orion_webview_tab_content_get_id(content).value);
        app->cpp_data.shared_tabs_vector.push_back(make_shared_content(g_object_ref(content)));
    }
    else
    {
        orion::log_error("attempted adding the same tab multiple times to global store");
    }
}

std::variant<std::monostate, std::shared_ptr<orion::Downloader>, orion::gtk::WeakRefWrapper>
orion_app_get_downloader_for_id(OrionApp* app, orion::DownloadId id)
{
    if(app->cpp_data.downloads.contains(id))
    {
        return app->cpp_data.downloads[id];
    }
    else
    {
        return std::monostate{};
    }
}

void
orion_app_add_download_with_id(OrionApp* app, std::variant<std::monostate, std::shared_ptr<orion::Downloader>, orion::gtk::WeakRefWrapper> downloader, orion::DownloadId id)
{
    app->cpp_data.downloads[id]=downloader;
}

bool
orion_app_remove_download_for_id(OrionApp* app, orion::DownloadId id)
{
    return app->cpp_data.downloads.erase(id);
}

orion::settings::Theme
orion_app_get_current_theme(OrionApp* app)
{
    g_return_val_if_fail(ORION_IS_APP(app), orion::settings::Theme::system);
    return app->cpp_data.current_theme;
}

void
orion_app_apply_theme_classes_to_window(OrionApp* app, GtkWidget* window)
{
    g_return_if_fail(ORION_IS_APP(app));
    g_return_if_fail(GTK_IS_WIDGET(window));

    static constexpr const char* kThemeClasses[] = {
        "orion-monochrome",
        "orion-theme-mono-black",
        "orion-theme-mono-graphite",
        "orion-theme-mono-ash",
        "orion-theme-mono-light",
    };

    for (const char* cls : kThemeClasses) {
        gtk_widget_remove_css_class(window, cls);
    }

    orion::settings::Theme theme = app->cpp_data.current_theme;
    if (orion::is_monochrome_theme(theme)) {
        gtk_widget_add_css_class(window, "orion-monochrome");
        const char* specific = orion::theme_css_class_name(theme);
        if (specific && *specific) {
            gtk_widget_add_css_class(window, specific);
        }
    }
}

static void
orion_app_apply_current_theme(OrionApp* app)
{
    AdwStyleManager* style_manager = adw_style_manager_get_default();
    orion::settings::Theme theme = app->cpp_data.current_theme;

    switch (theme) {
        case orion::settings::Theme::light:
            adw_style_manager_set_color_scheme(style_manager, ADW_COLOR_SCHEME_FORCE_LIGHT);
            break;
        case orion::settings::Theme::dark:
            adw_style_manager_set_color_scheme(style_manager, ADW_COLOR_SCHEME_FORCE_DARK);
            break;
        case orion::settings::Theme::monochrome_black:
        case orion::settings::Theme::monochrome_graphite:
        case orion::settings::Theme::monochrome_ash:
            adw_style_manager_set_color_scheme(style_manager, ADW_COLOR_SCHEME_FORCE_DARK);
            break;
        case orion::settings::Theme::monochrome_light:
            adw_style_manager_set_color_scheme(style_manager, ADW_COLOR_SCHEME_FORCE_LIGHT);
            break;
        default:
            adw_style_manager_set_color_scheme(style_manager, ADW_COLOR_SCHEME_DEFAULT);
            break;
    }

    GdkDisplay* display = gdk_display_get_default();
    if (display) {
        if (!app->theme_override_provider) {
            app->theme_override_provider = gtk_css_provider_new();
            gtk_style_context_add_provider_for_display(
                display,
                GTK_STYLE_PROVIDER(app->theme_override_provider),
                GTK_STYLE_PROVIDER_PRIORITY_USER + 1
            );
        }
        std::string css = orion::theme_override_css(theme, app->cpp_data.current_theme_tint);
        gtk_css_provider_load_from_string(app->theme_override_provider, css.c_str());
    }

    GList* windows = gtk_application_get_windows(GTK_APPLICATION(app));
    for (GList* l = windows; l != nullptr; l = l->next) {
        if (GTK_IS_WIDGET(l->data)) {
            orion_app_apply_theme_classes_to_window(app, GTK_WIDGET(l->data));
        }
    }
}

void
orion_app_update_theme(OrionApp* app, orion::ProfileId profile_id)
{
    orion::gtk::WeakRefWrapper app_weak(app);
    auto pending = std::make_shared<int>(2);
    auto finish_one = [app_weak, pending]() {
        if (--(*pending) > 0) {
            return;
        }
        auto app_strong = app_weak.lock();
        if (!app_strong) return;
        orion_app_apply_current_theme(ORION_APP(app_strong.get()));
    };

    global_core_api->get_setting(profile_id, orion::settings::appearance::theme,
        [app_weak, finish_one](orion::GetSettingReply<orion::settings::Theme> reply){
            VERIFY_LOG(reply.err);
            if (auto app_strong = app_weak.lock()) {
                ORION_APP(app_strong.get())->cpp_data.current_theme = reply.value;
            }
            finish_one();
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::appearance::tabs_title_bar_tint,
        [app_weak, finish_one](orion::GetSettingReply<std::string> reply){
            VERIFY_LOG(reply.err);
            if (auto app_strong = app_weak.lock()) {
                ORION_APP(app_strong.get())->cpp_data.current_theme_tint = reply.value;
            }
            finish_one();
        }
    );

    if (!app->cpp_data.theme_change_observer.value) {
        app->cpp_data.theme_change_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::appearance::theme,
            [app_weak](orion::SingleSettingChange<orion::settings::Theme> change){
                auto app_strong = app_weak.lock();
                if (!app_strong) return;
                OrionApp* self = ORION_APP(app_strong.get());
                self->cpp_data.current_theme = change.new_value;
                orion_app_apply_current_theme(self);
            }
        );
    }

    if (!app->cpp_data.theme_tint_change_observer.value) {
        app->cpp_data.theme_tint_change_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::appearance::tabs_title_bar_tint,
            [app_weak](orion::SingleSettingChange<std::string> change){
                auto app_strong = app_weak.lock();
                if (!app_strong) return;
                OrionApp* self = ORION_APP(app_strong.get());
                self->cpp_data.current_theme_tint = change.new_value;
                orion_app_apply_current_theme(self);
            }
        );
    }
}

static void
on_icon_theme_changed(GtkIconTheme* theme, GtkStringList* list)
{
    char** names = gtk_icon_theme_get_icon_names(theme);
    defer([names]{ g_strfreev(names); });
    uint n_items = g_list_model_get_n_items(G_LIST_MODEL(list));
    gtk_string_list_splice(list, 0, n_items, names);
}

GtkStringList*
orion_app_get_icon_theme_string_list(OrionApp* app)
{
    if(!app->icon_theme_string_list)
    {
        GtkIconTheme* theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
        gchar** names = gtk_icon_theme_get_icon_names(theme);

        defer([names]{ g_strfreev(names); });

        app->icon_theme_string_list = gtk_string_list_new(names);

        g_signal_connect_object(theme, "changed", G_CALLBACK(on_icon_theme_changed), app->icon_theme_string_list, G_CONNECT_DEFAULT);
    }
    return app->icon_theme_string_list;
}

ProfileDataHolder*
orion_app_ref_profile_data_holder(orion::ProfileId id)
{
    orion::log_verbose("orion_app_ref_profile_data_holder: id=%lld", id.value);
    OrionApp* self = ORION_APP(g_application_get_default());
    if(!self->cpp_data.profile_data_holders.contains(id))
    {
        self->cpp_data.profile_data_holders.try_emplace(id, 0, profile_data_holder_new(id));
    }
    self->cpp_data.profile_data_holders.at(id).first++;
    return self->cpp_data.profile_data_holders.at(id).second.get();
}

void
orion_app_unref_profile_data_holder(orion::ProfileId id)
{
    orion::log_verbose("orion_app_unref_profile_data_holder: id=%lld", id.value);
    OrionApp* self = ORION_APP(g_application_get_default());
    if(!self->cpp_data.profile_data_holders.contains(id))
    {
        orion::log_error("orion_app_unref_profile_data_holder(): attempted to unref for profile id not in store");
        return;
    }

    self->cpp_data.profile_data_holders.at(id).first--;
    if(self->cpp_data.profile_data_holders.at(id).first <= 0)
    {
        orion::log_verbose(
            "orion_app_unref_profile_data_holder: ref_count=%d",
            G_OBJECT(self->cpp_data.profile_data_holders.at(id).second.get())->ref_count);
        self->cpp_data.profile_data_holders.erase(id);
    }
}


void
orion_app_set_accels_for_action(OrionApp* app, const std::string& action_name, const std::vector<std::string>& accels, GtkPropagationPhase phase)
{
    assert(phase == GTK_PHASE_BUBBLE || phase == GTK_PHASE_CAPTURE);
    auto& map = (phase == GTK_PHASE_BUBBLE) ? (app->cpp_data.bubble_accels) : (app->cpp_data.capture_accels);
    std::vector<std::pair<guint, GdkModifierType>> parsed_accels;
    for(const std::string& accel : accels)
    {
        if(auto normalized = orion::normalize_accel_string(accel))
        {
            parsed_accels.push_back({normalized->keyval, normalized->mods});
        }
    }

    std::erase_if(map, [&action_name](const auto& pair) {
        return pair.second == action_name;
    });

    for(auto& accel : parsed_accels)
    {
        map[accel] = action_name;
    }
}

static gboolean
window_key_pressed(GtkEventController* controller, guint keyval, guint keycode, GdkModifierType state, std::map<std::pair<guint, GdkModifierType>, std::string>* accel_map)
{
    GtkWidget* widget = gtk_event_controller_get_widget(controller);
    if(gtk_event_controller_get_propagation_phase(controller) == GTK_PHASE_CAPTURE && MAIN_IS_WINDOW(widget))
    {
        if(main_window_handle_tab_switcher_key(MAIN_WINDOW(widget), keyval, state))
        {
            return TRUE;
        }
    }

    std::pair<guint, GdkModifierType> key = {gdk_keyval_to_lower(keyval), GdkModifierType(gtk_accelerator_get_default_mod_mask() & state)};
    if(accel_map->contains(key))
    {
        const std::string& action = accel_map->at(key);
        if(MAIN_IS_WINDOW(widget) && main_window_is_command_bar_open(MAIN_WINDOW(widget)))
        {
            if(action != "win.command-bar-new-tab"
                && action != "win.command-bar"
                && action != "win.command-bar-tabs")
            {
                return FALSE;
            }
        }
        if(MAIN_IS_WINDOW(widget) && main_window_is_omnibox_popover_open(MAIN_WINDOW(widget)))
        {
            if(action == "win.new-window" || action == "win.print")
            {
                return FALSE;
            }
        }
        if(action.starts_with("win."))
        {
            if(!G_IS_ACTION_MAP(widget))
            {
                return FALSE;
            }
            GAction* act = g_action_map_lookup_action(G_ACTION_MAP(widget), action.c_str() + 4);
            if(!act || !g_action_get_enabled(act))
            {
                return FALSE;
            }
        }
        else if(action.starts_with("app."))
        {
            GApplication* app = g_application_get_default();
            if(!app || !G_IS_ACTION_MAP(app))
            {
                return FALSE;
            }
            GAction* act = g_action_map_lookup_action(G_ACTION_MAP(app), action.c_str() + 4);
            if(!act || !g_action_get_enabled(act))
            {
                return FALSE;
            }
        }
        return gtk_widget_activate_action(widget, action.c_str(), NULL);
    }
    return FALSE;
}

static void
orion_app_window_added(GtkApplication* app, GtkWindow* window)
{
    OrionApp* self = ORION_APP(app);

    GtkEventController* bubble_controller = gtk_event_controller_key_new();
    GtkEventController* capture_controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(bubble_controller, GTK_PHASE_BUBBLE);
    gtk_event_controller_set_propagation_phase(capture_controller, GTK_PHASE_CAPTURE);
    //this user data usage is safe, app object outlives windows
    g_signal_connect(bubble_controller, "key-pressed", G_CALLBACK(window_key_pressed), &self->cpp_data.bubble_accels);
    g_signal_connect(capture_controller, "key-pressed", G_CALLBACK(window_key_pressed), &self->cpp_data.capture_accels);
    gtk_widget_add_controller(GTK_WIDGET(window), bubble_controller);
    gtk_widget_add_controller(GTK_WIDGET(window), capture_controller);

    GTK_APPLICATION_CLASS(orion_app_parent_class)->window_added(app, window);
}

static void
orion_app_setup_profile_observer(OrionApp* self)
{
    orion::gtk::WeakRefWrapper self_weak(self);

    orion::ObserverId observer_id = global_core_api->profiles_change().add_observer(
    [self_weak](const orion::ProfilesChange& change){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        OrionApp* self = ORION_APP(self_strong.get());

        for(orion::ProfileId deleted_profile_id : change.deleted) {
            orion_app_wait_for_profile_async_ops(
                self, deleted_profile_id,
                {orion::PrivateMode::no, orion::PrivateMode::yes},
                [deleted_profile_id, self_weak] {
                    auto self_strong = self_weak.lock();
                    if(!self_strong) return;
                    OrionApp* self = ORION_APP(self_strong.get());
                    self->cpp_data.kagi_services.erase(deleted_profile_id);
                    self->cpp_data.private_kagi_services.erase(deleted_profile_id);
                });
        }
    });

    self->cpp_data.profile_observer = observer_id;
}

static void
setup_accels(OrionApp* self)
{
	orion::register_accels(self);
    orion::gtk::WeakRefWrapper app_weak(self);

    // note: this setting is not profile-specific (nor main window-specific), always use default profile
    global_core_api->get_default_profile_id([app_weak](orion::GetDefaultProfileIdReply reply){
        VERIFY_LOG(reply.err);
        orion::ProfileId default_profile_id = reply.profile_id;

        auto app_strong = app_weak.lock();
        if (!app_strong) return;
        OrionApp* app = ORION_APP(app_strong.get());

        global_core_api->get_setting(
            default_profile_id, orion::settings::tabs::use_ctrl_z_to_undo_close_tab,
            [default_profile_id,app_weak](orion::GetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);

                auto app_strong = app_weak.lock();
                if (!app_strong) return;
                OrionApp* self = ORION_APP(app_strong.get());

                bool is_enabled = reply.value;
                // note: this setting is not profile-specific (nor main window-specific)
                orion::undo_tab_close_accel_set_enabled(
                    self,
                    is_enabled
                );
            });
            
        // always use default profile when changing use_ctrl_z_to_undo_close_tab setting
        app->cpp_data.use_ctrl_z_to_undo_close_tab_observer = global_core_api->add_single_setting_change_observer(
            orion::settings::tabs::use_ctrl_z_to_undo_close_tab,
            [app_weak,default_profile_id](orion::SingleSettingChange<bool> change){
                auto app_strong = app_weak.lock();
                if (!app_strong) return;
                OrionApp* self = ORION_APP(app_strong.get());

                bool is_enabled = change.new_value;
                orion::undo_tab_close_accel_set_enabled(
                    self,
                    is_enabled
                );
            }
        );
    });

    orion::register_ctrl_num_accels(self);
}

void
orion_app_schedule_download_for_opening(OrionApp* app, orion::DownloadId id)
{
    auto existing = std::find(app->cpp_data.downloads_to_open.cbegin(), app->cpp_data.downloads_to_open.cend(), id);
    if(existing == app->cpp_data.downloads_to_open.cend())
    {
        orion::log_verbose("scheduled for opening: %li", id.value);
        app->cpp_data.downloads_to_open.push_back(id);
    }
}

static void
orion_app_handle_downloads_change(OrionApp* app, const orion::DownloadsChange& change)
{
    for(auto& updated : change.updated)
    {
        auto download = std::find_if(app->cpp_data.downloads_to_open.cbegin(), app->cpp_data.downloads_to_open.cend(), [id = updated.id](orion::DownloadId download_to_open){ return download_to_open == id; });
        if(download != app->cpp_data.downloads_to_open.cend())
        {
            switch(updated.operation_state)
            {
                case orion::DownloadOperationState::downloading:
                    break;
                case orion::DownloadOperationState::paused:
                    break;
                case orion::DownloadOperationState::cancelled:
                    app->cpp_data.downloads_to_open.erase(download);
                    break;
                case orion::DownloadOperationState::cancelling:
                    app->cpp_data.downloads_to_open.erase(download);
                    break;
                case orion::DownloadOperationState::failed:
                    app->cpp_data.downloads_to_open.erase(download);
                    break;
                case orion::DownloadOperationState::finished:
                    app->cpp_data.downloads_to_open.erase(download);
                    {
                        orion::log_verbose("opening download");
                        std::filesystem::path path = std::filesystem::path(updated.path)/updated.name;
                        GFile* file = g_file_new_for_path(path.c_str());
                        defer([file]{ g_object_unref(file); });
                        GtkFileLauncher* launcher = gtk_file_launcher_new(file);
                        defer([launcher]{ g_object_unref(launcher); });
                        gtk_file_launcher_launch(launcher, NULL, NULL, NULL, NULL);
                    }
                    break;
            }
        }
    }
    for(auto& deleted : change.deleted)
    {
        auto download = std::find_if(app->cpp_data.downloads_to_open.cbegin(), app->cpp_data.downloads_to_open.cend(), [id = deleted](orion::DownloadId download_to_open){ return download_to_open == id; });
        if(download != app->cpp_data.downloads_to_open.cend())
        {
            app->cpp_data.downloads_to_open.erase(download);
        }
    }
}


static void
orion_app_handle_tabs_change(OrionApp* app, const orion::TabsChange& change)
{
    auto& shared_pinned_tabs = app->cpp_data.shared_tabs_vector;
    for(auto& tab : change.deleted)
    {
        auto it = std::find_if(shared_pinned_tabs.begin(), shared_pinned_tabs.end(),
            [id = tab](std::shared_ptr<OrionWebviewTabContent> content){ return id == orion_webview_tab_content_get_id(content.get()); });
        if(it!=shared_pinned_tabs.end())
        {
            shared_pinned_tabs.erase(it);
        }
    }
}

struct ParsedCliArgs {
    std::vector<std::string> uris;
    bool new_window = false;
    bool private_mode = false;
    bool had_rejected_uris = false;
    std::optional<orion::TabId> focus_tab_id;
    std::string activation_token;
};

static ParsedCliArgs parse_cli_args(const std::vector<std::string>& args, bool is_remote);

void
orion_app_startup(OrionApp* self)
{
    setup_accels(self);
    dew_mpris_init(GTK_APPLICATION(self));

    orion_app_setup_profile_observer(self);

    self->cpp_data.notification_provider =
        std::make_unique<cirrus::LinuxNotificationProvider>(global_core_api.get());
    global_core_api->set_notification_provider(self->cpp_data.notification_provider.get());

    global_core_api->set_filter_list_auto_update_handler(
        [self](std::vector<orion::FilterListDto> filter_lists) {
            if (!self->is_running || filter_lists.empty()) return;

            const orion::ProfileId profile_id = filter_lists.front().profile_id;
            auto profile_world = orion_app_get_profile_world(self, profile_id, orion::PrivateMode::no);
            if (auto webview_factory = profile_world
                    ? orion_app_get_web_view_factory(*profile_world).lock()
                    : nullptr) {
                orion::contentblock::setup_filter_lists_from_urls(
                    webview_factory.get(), filter_lists, true);    
            }
        });

    self->is_running = true;

    // Open the default profile immediately without blocking behind startup cleanup
    orion::gtk::WeakRefWrapper app_weak(self);
    global_core_api->get_default_profile_id([app_weak](orion::GetDefaultProfileIdReply reply) {
        VERIFY_LOG(reply.err);
        orion::ProfileId default_profile_id = reply.profile_id;

#ifdef _DEBUG
        // Run core API / crypto / libsecret self-tests only in debug builds.
        auto test_timeout = 10s;
        auto started_at = std::chrono::steady_clock::now();
        orion::test_core_api(global_core_api.get(), test_timeout, [started_at](orion::Error err){
            if (err) {
                orion::log_error("core api test FAILED: %s", err.message().c_str());
            } else {
                auto took_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started_at
                ).count();
                orion::log_verbose("core api test OK (took %lld ms)", took_ms);
            }
        });
        orion::crypto::crypto_test();
        orion::libsecret::test_libsecret(APPLICATION_ID);
        orion::punycode::punycode_test();
#endif

        //orion::libsecret::log_password_items(APPLICATION_ID);
        //orion::polkit::verify_password();
        //orion::portal_secret::test_portal_secret();
        //orion::libportal::test_libportal();

        std::string initial_uri;
        if (auto app_strong = app_weak.lock()) {
            OrionApp* app = ORION_APP(app_strong.get());
            app->cpp_data.default_profile_id = default_profile_id;

            // Apply saved theme immediately BEFORE opening the initial window so frame 1
            // renders directly in the user's theme with zero Light-to-Dark flash.
            orion_app_update_theme(app, default_profile_id);

            // Consume the first CLI URI on cold launch so profile::open() creates the
            // initial tab directly with that URI (zero Start Page flash).
            if (!app->cpp_data.pending_startup_args.empty()) {
                ParsedCliArgs parsed = parse_cli_args(app->cpp_data.pending_startup_args, /*is_remote=*/false);
                if (!parsed.private_mode && !parsed.new_window && !parsed.focus_tab_id.has_value() && !parsed.uris.empty()) {
                    initial_uri = parsed.uris.front();
                    if (parsed.uris.size() > 1) {
                        app->cpp_data.pending_extra_window_uris.insert(
                            app->cpp_data.pending_extra_window_uris.end(),
                            parsed.uris.begin() + 1,
                            parsed.uris.end());
                    }
                    if (!parsed.activation_token.empty()) {
                        app->cpp_data.pending_window_activation_token = std::move(parsed.activation_token);
                    }
                    app->cpp_data.pending_startup_args.clear();
                }
            }

            // Defer non-critical download & private cache cleanup until after first paint.
            if (app->cpp_data.deferred_startup_cleanup_id == 0) {
                auto* weak_holder = new orion::gtk::WeakRefWrapper(app);
                app->cpp_data.deferred_startup_cleanup_id = g_timeout_add_seconds_full(
                    G_PRIORITY_LOW,
                    3,
                    +[](gpointer user_data) -> gboolean {
                        auto* holder = static_cast<orion::gtk::WeakRefWrapper*>(user_data);
                        auto strong = holder->lock();
                        if (!strong) {
                            return G_SOURCE_REMOVE;
                        }
                        OrionApp* app = ORION_APP(strong.get());
                        app->cpp_data.deferred_startup_cleanup_id = 0;
                        if (!app->is_running || app->is_quitting) {
                            return G_SOURCE_REMOVE;
                        }
                        orion_app_for_each_profile(
                            orion_app_get_profile_fns_for_quit_and_start(true),
                            [](orion::Error err) {
                                VERIFY_LOG(err);
                            });
                        return G_SOURCE_REMOVE;
                    },
                    weak_holder,
                    +[](gpointer user_data) {
                        delete static_cast<orion::gtk::WeakRefWrapper*>(user_data);
                    });
            }
        }

        orion::profile::open(default_profile_id, initial_uri);
    });

    self->cpp_data.tabs_change_observer = global_core_api->tabs_change().add_observer(
        [self](const orion::TabsChange& change){
            orion_app_handle_tabs_change(self, change);
        });
    self->cpp_data.downloads_observer = global_core_api->downloads_change().add_observer(
        [self](const orion::DownloadsChange& change){
            if(!(self->cpp_data.downloads_to_open.size()))
            {
                return;
            }
            orion_app_handle_downloads_change(self, change);
        });
    self->cpp_data.programmable_buttons_observer = global_core_api->programmable_buttons_change().add_observer(
        [](const orion::ProgrammableButtonsChange& change){
            for(auto& created: change.created)
            {
                if(created.title.empty())
                {
                    orion::UpdateProgrammableButtonQuery query{};
                    query.id = created.id.value();
                    query.update_title = true;
                    query.title = _("Programmable Button");

                    global_core_api->update_programmable_button(query, [](orion::Error err){ VERIFY_LOG(err); });
                }
            }
        }
    );
}

static void
on_app_activate(GApplication* app)
{
    //OrionApp* self = ORION_APP(app);
}

static gboolean
orion_app_dbus_register(GApplication* app, GDBusConnection* conn, const char* object_path, GError** error)
{
    orion::log_verbose("orion_app_dbus_register");
    return G_APPLICATION_CLASS(orion_app_parent_class)->dbus_register(app, conn, object_path, error);
}

// note: do not use this, it will never be called, see main.cpp for details
static void
orion_app_dbus_unregister(GApplication* app, GDBusConnection* conn, const char* object_path)
{
    orion::log_verbose("orion_app_dbus_unregister");
}

static bool
is_allowed_cli_uri(const std::string& uri, bool is_remote)
{
    if (uri.empty()) {
        return false;
    }
    for (char c : uri) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7f) {
            return false;
        }
    }

    char* raw_scheme = g_uri_parse_scheme(uri.c_str());
    if (!raw_scheme) {
        return false;
    }
    std::string scheme(raw_scheme);
    g_free(raw_scheme);

    for (char& ch : scheme) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }

    if (scheme == "http" || scheme == "https") {
        return uri.size() > scheme.size() + 3
            && uri.compare(scheme.size(), 3, "://") == 0;
    }

    if (!is_remote && scheme == "about") {
        return g_ascii_strcasecmp(uri.c_str(), "about:blank") == 0;
    }

    if (scheme == "file") {
        std::string file_uri = uri;
        if (const size_t cut = file_uri.find_first_of("?#"); cut != std::string::npos) {
            file_uri.resize(cut);
        }
        char* local_path = g_filename_from_uri(file_uri.c_str(), nullptr, nullptr);
        if (!local_path) {
            return false;
        }
        defer([local_path] { g_free(local_path); });
        std::error_code ec;
        return std::filesystem::is_regular_file(local_path, ec) && !ec;
    }

    return false;
}

static std::string
normalize_cli_target_to_uri(const std::string& raw)
{
    size_t start = 0;
    while (start < raw.size() && std::isspace(static_cast<unsigned char>(raw[start]))) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
        --end;
    }
    if (start == end) {
        return {};
    }
    const std::string trimmed = raw.substr(start, end - start);

    if (char* scheme = g_uri_parse_scheme(trimmed.c_str())) {
        g_free(scheme);
        return trimmed;
    }

    if (g_path_is_absolute(trimmed.c_str()) && g_file_test(trimmed.c_str(), G_FILE_TEST_IS_REGULAR)) {
        GError* err = nullptr;
        char* uri = g_filename_to_uri(trimmed.c_str(), nullptr, &err);
        if (uri) {
            std::string out(uri);
            g_free(uri);
            return out;
        }
        g_clear_error(&err);
    }

    return "https://" + trimmed;
}

static ParsedCliArgs
parse_cli_args(const std::vector<std::string>& args, bool is_remote)
{
    ParsedCliArgs parsed;
    constexpr std::string_view kActivationTokenPrefix = "--orion-activation-token=";
    constexpr std::string_view kFocusTabPrefix = "--focus-tab=";
    bool positional_only = false;

    auto try_set_focus_tab = [&parsed](const std::string& raw_id) {
        int64_t tab_id_val = 0;
        if (!orion::str::try_parse_int64(raw_id, &tab_id_val) && tab_id_val > 0) {
            parsed.focus_tab_id = orion::TabId{tab_id_val};
        } else {
            orion::log_warning("parse_cli_args: invalid --focus-tab id: %s", raw_id.c_str());
        }
    };

    // Skip argv[0] (executable path)
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg.empty()) {
            continue;
        }

        if (!positional_only) {
            if (arg == "--") {
                positional_only = true;
                continue;
            }
            if (arg.rfind(kActivationTokenPrefix, 0) == 0) {
                parsed.activation_token = arg.substr(kActivationTokenPrefix.size());
                continue;
            }
            if (arg == "--focus-tab") {
                if (i + 1 < args.size()) {
                    try_set_focus_tab(args[++i]);
                }
                continue;
            }
            if (arg.rfind(kFocusTabPrefix, 0) == 0) {
                try_set_focus_tab(arg.substr(kFocusTabPrefix.size()));
                continue;
            }
            if (arg == "--private" || arg == "--incognito" || arg == "--private-window" || arg == "--inprivate") {
                parsed.private_mode = true;
                continue;
            }
            if (arg == "--new-window" || arg == "-n") {
                parsed.new_window = true;
                continue;
            }
            if (arg == "--new-tab" || arg == "-t" || arg == "--debug" || arg == "--no-remote" || arg == "-no-remote") {
                continue;
            }
            if (arg[0] == '-') {
                continue;
            }
        }

        std::string uri = normalize_cli_target_to_uri(arg);
        if (!uri.empty()) {
            if (is_allowed_cli_uri(uri, is_remote)) {
                parsed.uris.push_back(std::move(uri));
            } else {
                parsed.had_rejected_uris = true;
                orion::log_warning("%s: rejecting disallowed URI: %s",
                    is_remote ? "on_remote_activate" : "parse_cli_args",
                    uri.c_str());
            }
        }
    }

    return parsed;
}

static bool
focus_tab_by_id(OrionApp* self, orion::TabId tab_id, const std::string& activation_token)
{
    if (!self || tab_id.value <= 0) {
        return false;
    }

    for (GList* l = gtk_application_get_windows(GTK_APPLICATION(self)); l != nullptr; l = l->next) {
        if (!MAIN_IS_WINDOW(l->data)) {
            continue;
        }
        MainWindow* win = MAIN_WINDOW(l->data);
        OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(win);
        if (!tab_view) {
            continue;
        }
        AdwTabPage* page = orion_webview_tab_view_get_page_with_tab_id(tab_view, tab_id);
        if (!page) {
            continue;
        }

        orion_webview_tab_view_set_selected_page(tab_view, page);
        if (!activation_token.empty()) {
            gtk_window_set_startup_id(GTK_WINDOW(win), activation_token.c_str());
        }
        gtk_window_present(GTK_WINDOW(win));
        return true;
    }

    return false;
}

static MainWindow*
find_target_main_window(OrionApp* self, bool prefer_private)
{
    GtkWindow* active = gtk_application_get_active_window(GTK_APPLICATION(self));
    if (active && MAIN_IS_WINDOW(active)) {
        const bool is_priv = orion_window_get_private_mode(ORION_WINDOW(active)) == orion::PrivateMode::yes;
        if (is_priv == prefer_private) {
            return MAIN_WINDOW(active);
        }
    }

    for (GList* l = gtk_application_get_windows(GTK_APPLICATION(self)); l != nullptr; l = l->next) {
        if (!MAIN_IS_WINDOW(l->data)) {
            continue;
        }
        MainWindow* candidate = MAIN_WINDOW(l->data);
        const bool is_priv = orion_window_get_private_mode(ORION_WINDOW(candidate)) == orion::PrivateMode::yes;
        if (is_priv == prefer_private) {
            return candidate;
        }
    }

    // Never fall back to a Private Window for normal external URLs (or vice versa).
    return nullptr;
}

static void
open_uris_in_main_window(
    MainWindow* win,
    const std::vector<std::string>& uris,
    const std::string& activation_token,
    bool reuse_empty_initial_tab = false,
    bool allow_async_hydration_wait = true)
{
    if (!win || uris.empty()) {
        return;
    }

    OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(win);
    if (!tab_view) {
        return;
    }

    main_window_focus_page_content_for_navigation(win);

    size_t start_idx = 0;
    if (reuse_empty_initial_tab && orion_webview_tab_view_get_n_pages(tab_view) == 1) {
        OrionWebviewTabContent* current = orion_webview_tab_view_get_current_tab_content(tab_view);
        if (!current && allow_async_hydration_wait && global_core_api) {
            AdwTabView* adw_view = orion_webview_tab_view_get_actual_view(tab_view);
            AdwTabPage* page0 = adw_view ? adw_tab_view_get_nth_page(adw_view, 0) : nullptr;
            GtkWidget* child = page0 ? adw_tab_page_get_child(page0) : nullptr;
            if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
                const orion::TabId initial_tab_id =
                    orion_webview_tab_container_get_id(ORION_WEBVIEW_TAB_CONTAINER(child));
                orion::gtk::WeakRefWrapper win_weak(win);
                global_core_api->get_tab_back_forward_list_entries(
                    initial_tab_id,
                    [win_weak, uris, activation_token](orion::GetTabBackForwardListReply) {
                        if (auto win_strong = win_weak.lock()) {
                            open_uris_in_main_window(
                                MAIN_WINDOW(win_strong.get()),
                                uris,
                                activation_token,
                                /*reuse_empty_initial_tab=*/true,
                                /*allow_async_hydration_wait=*/false);
                        }
                    });
                return;
            }
        }
        if (current && !orion_webview_tab_content_can_go_forward(current)) {
            const std::string cur_uri = orion_webview_tab_content_get_uri(current).uri();
            if (cur_uri.empty()
                || cur_uri == "about:blank"
                || cur_uri == "orion://newtab/"
                || cur_uri == "orion://newtab") {
                orion_webview_tab_content_load_uri(current, orion::Uri::parse_strict(uris[0].c_str()));
                main_window_focus_page_content_for_navigation(win);
                start_idx = 1;
            }
        }
    }

    for (size_t i = start_idx; i < uris.size(); ++i) {
        OrionWebviewTabViewNewTabOptions opts{
            .focus_address_entry = false,
            .autoselect = (i + 1 == uris.size()),
            .ignore_when_opening_setting = true,
        };
        orion_webview_tab_view_new_tab_with_uri(tab_view, uris[i].c_str(), opts);
    }

    if (!activation_token.empty()) {
        gtk_window_set_startup_id(GTK_WINDOW(win), activation_token.c_str());
    }
    gtk_window_present(GTK_WINDOW(win));
}

static void
open_parsed_cli_args(
    OrionApp* self,
    const ParsedCliArgs& parsed,
    MainWindow* loaded_window_override = nullptr,
    bool reuse_empty_initial_tab = false)
{
    if (parsed.focus_tab_id.has_value()) {
        if (focus_tab_by_id(self, *parsed.focus_tab_id, parsed.activation_token)) {
            return;
        }
        if (parsed.uris.empty() && !parsed.new_window && !parsed.private_mode) {
            if (MainWindow* existing = loaded_window_override ? loaded_window_override : find_target_main_window(self, false)) {
                if (!parsed.activation_token.empty()) {
                    gtk_window_set_startup_id(GTK_WINDOW(existing), parsed.activation_token.c_str());
                }
                gtk_window_present(GTK_WINDOW(existing));
            } else {
                self->cpp_data.pending_focus_tab_id = parsed.focus_tab_id;
                self->cpp_data.pending_focus_activation_token = parsed.activation_token;
            }
            return;
        }
    }

    if (!parsed.uris.empty() && !parsed.new_window && !parsed.private_mode) {
        MainWindow* target = nullptr;
        if (loaded_window_override
            && orion_window_get_private_mode(ORION_WINDOW(loaded_window_override)) == orion::PrivateMode::no) {
            target = loaded_window_override;
        } else {
            target = find_target_main_window(self, false);
        }
        if (target && main_window_get_webview_tab_view(target)) {
            open_uris_in_main_window(target, parsed.uris, parsed.activation_token, reuse_empty_initial_tab);
            return;
        }
    }

    orion::ProfileId profile_id = self->cpp_data.default_profile_id.value
        ? self->cpp_data.default_profile_id
        : orion::ProfileId{1};
    orion::profile::FocusMode focus_mode = orion::profile::FocusMode::no;
    orion::PrivateMode private_mode = parsed.private_mode ? orion::PrivateMode::yes : orion::PrivateMode::no;

    GtkWindow* active = gtk_application_get_active_window(GTK_APPLICATION(self));
    OrionWindow* ref_win = (active && ORION_IS_WINDOW(active)) ? ORION_WINDOW(active) : nullptr;
    if (!ref_win) {
        if (MainWindow* existing = find_target_main_window(self, false)) {
            ref_win = ORION_WINDOW(existing);
        }
    }

    if (ref_win) {
        profile_id = orion_window_get_profile_id(ref_win);
        if (G_IS_ACTION_MAP(ref_win) && orion::gtk::get_boolean_action_state(G_ACTION_MAP(ref_win), "toggle-focus-mode")) {
            focus_mode = orion::profile::FocusMode::yes;
        }
        if (!parsed.private_mode && parsed.uris.empty() && !parsed.new_window) {
            private_mode = orion_window_get_private_mode(ref_win);
        }
    }

    if (!parsed.activation_token.empty()) {
        self->cpp_data.pending_window_activation_token = parsed.activation_token;
    }

    if (!parsed.uris.empty()) {
        if (parsed.uris.size() > 1) {
            self->cpp_data.pending_extra_window_uris.insert(
                self->cpp_data.pending_extra_window_uris.end(),
                parsed.uris.begin() + 1,
                parsed.uris.end());
        }
        orion::profile::open_new_window_with_uri(profile_id, focus_mode, private_mode, parsed.uris.front());
        return;
    }

    orion::profile::open_new_window(profile_id, focus_mode, private_mode);
}

void
orion_app_set_startup_args(OrionApp* self, std::vector<std::string> args)
{
    if (!self) {
        return;
    }
    self->cpp_data.pending_startup_args = std::move(args);
}

void
orion_app_handle_window_loaded(OrionApp* self, MainWindow* win)
{
    if (!self || !win) {
        return;
    }

    if (self->cpp_data.pending_focus_tab_id.has_value()) {
        if (focus_tab_by_id(self, *self->cpp_data.pending_focus_tab_id, self->cpp_data.pending_focus_activation_token)) {
            self->cpp_data.pending_focus_tab_id.reset();
            self->cpp_data.pending_focus_activation_token.clear();
        }
    }

    if (!self->cpp_data.pending_window_activation_token.empty()) {
        std::string token = std::move(self->cpp_data.pending_window_activation_token);
        self->cpp_data.pending_window_activation_token.clear();
        gtk_window_set_startup_id(GTK_WINDOW(win), token.c_str());
        gtk_window_present(GTK_WINDOW(win));
    }

    if (!self->cpp_data.pending_extra_window_uris.empty()) {
        auto extra_uris = std::move(self->cpp_data.pending_extra_window_uris);
        self->cpp_data.pending_extra_window_uris.clear();
        open_uris_in_main_window(win, extra_uris, {});
    }

    if (self->cpp_data.pending_startup_args.empty()) {
        return;
    }

    auto args = std::move(self->cpp_data.pending_startup_args);
    self->cpp_data.pending_startup_args.clear();

    ParsedCliArgs parsed = parse_cli_args(args, /*is_remote=*/false);
    if (parsed.uris.empty() && !parsed.private_mode && !parsed.focus_tab_id.has_value()) {
        return;
    }

    if (parsed.focus_tab_id.has_value()) {
        if (!focus_tab_by_id(self, *parsed.focus_tab_id, parsed.activation_token)) {
            self->cpp_data.pending_focus_tab_id = parsed.focus_tab_id;
            self->cpp_data.pending_focus_activation_token = parsed.activation_token;
        }
        if (parsed.uris.empty() && !parsed.private_mode) {
            return;
        }
    }

    if (parsed.private_mode) {
        const bool already_private = orion_window_get_private_mode(ORION_WINDOW(win)) == orion::PrivateMode::yes;
        if (already_private && !parsed.uris.empty()) {
            open_uris_in_main_window(win, parsed.uris, parsed.activation_token);
            return;
        }
        open_parsed_cli_args(self, parsed);
        return;
    }

    open_parsed_cli_args(self, parsed, win, /*reuse_empty_initial_tab=*/true);
}

static void
on_remote_activate(GAction* action, GVariant* parameter, OrionApp* self)
{
    (void)action;
    std::vector<std::string> args;
    if (parameter && g_variant_is_of_type(parameter, G_VARIANT_TYPE_STRING_ARRAY)) {
        gsize len = 0;
        const gchar** strv = g_variant_get_strv(parameter, &len);
        args.reserve(len);
        for (gsize i = 0; i < len; ++i) {
            if (strv[i]) {
                args.emplace_back(strv[i]);
            }
        }
        g_free(strv);
    }

    ParsedCliArgs parsed = parse_cli_args(args, /*is_remote=*/true);
    if (parsed.uris.empty() && parsed.had_rejected_uris && !parsed.new_window && !parsed.private_mode && !parsed.focus_tab_id.has_value()) {
        return;
    }
    open_parsed_cli_args(self, parsed);
}

static void
orion_app_init(OrionApp* self)
{
    orion::log_verbose("orion_app_init");

    std::construct_at(&self->cpp_data);

    GSimpleAction* remote_activate_action = g_simple_action_new("remote-activate", G_VARIANT_TYPE("as"));
    g_signal_connect(remote_activate_action, "activate", G_CALLBACK(on_remote_activate), self);
    g_action_map_add_action(G_ACTION_MAP(self), G_ACTION(remote_activate_action));
    g_object_unref(remote_activate_action);
}

// this is workaround for proper finalize call, see main.cpp for details
void
orion_app_cleanup(OrionApp* self)
{
    orion::log_verbose("orion_app_cleanup");
    if (self->cpp_data.deferred_startup_cleanup_id != 0) {
        g_source_remove(self->cpp_data.deferred_startup_cleanup_id);
        self->cpp_data.deferred_startup_cleanup_id = 0;
    }
    dew_mpris_shutdown();
    orion::icp::shutdown_managed_daemon();

    global_core_api->set_filter_list_auto_update_handler({});
    global_core_api->set_notification_provider(nullptr);
    self->cpp_data.notification_provider.reset();

    for(auto& pair : self->cpp_data.downloads)
    {
        auto& download = pair.second;
        if(const std::shared_ptr<orion::Downloader>* downloader = std::get_if<std::shared_ptr<orion::Downloader>>(&download))
        {
            (*downloader)->cancel();
        }
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        else if(const orion::gtk::WeakRefWrapper* downloader = std::get_if<orion::gtk::WeakRefWrapper>(&download))
        {
            auto downloader_strong = (*downloader).lock();
            if(downloader_strong)
            {
                webkit_download_cancel(WEBKIT_DOWNLOAD(downloader_strong.get()));
            }
        }
#endif
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    for(auto& pair : self->cpp_data.webkit_user_scripts)
    {
        webkit_user_script_unref(pair.second);
    }
    g_clear_pointer(&self->reader_mode_font_style_sheet, webkit_user_style_sheet_unref);
    g_clear_pointer(&self->page_tweaks_content_blockers_hide_style_sheet, webkit_user_style_sheet_unref);
    g_clear_pointer(&self->page_tweaks_dark_mode_style_sheet, webkit_user_style_sheet_unref);
#endif
    orion_app_clear_clipboard(self);

    std::destroy_at(&self->cpp_data);
    if (self->theme_override_provider) {
        GdkDisplay* display = gdk_display_get_default();
        if (display) {
            gtk_style_context_remove_provider_for_display(display, GTK_STYLE_PROVIDER(self->theme_override_provider));
        }
        g_clear_object(&self->theme_override_provider);
    }
    g_clear_object(&self->icon_theme_string_list);
    g_clear_object(&self->default_fonts_string_list);
    g_clear_object(&self->reader_mode_font_map);

    GApplication* app = G_APPLICATION(self);
    if (GDBusConnection* conn = g_application_get_dbus_connection(app)) {
        G_APPLICATION_CLASS(orion_app_parent_class)->dbus_unregister(app, conn, g_application_get_dbus_object_path(app));
    }
}

// note: do not use this, it will never be called, see main.cpp for details
static void
orion_app_dispose(GObject* object)
{
    G_OBJECT_CLASS(orion_app_parent_class)->dispose(object);
}

// note: do not use this, it will never be called, see main.cpp for details
static void
orion_app_finalize(GObject* object)
{
    //OrionApp* self = ORION_APP(object);
    G_OBJECT_CLASS(orion_app_parent_class)->finalize(object);
}

OrionApp*
orion_app_new(bool non_unique)
{
	GApplicationFlags flags = non_unique ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_DEFAULT_FLAGS;

	// gresource prefix: /com/kagi/Orion
    OrionApp* app = ORION_APP(g_object_new(ORION_APP_TYPE,
        "application-id", APPLICATION_ID,
        "flags", flags,
        NULL
    ));
    
	g_signal_connect(app, "activate", G_CALLBACK(on_app_activate), NULL);

	return app;
}

static void
orion_app_class_init(OrionAppClass* klass)
{
    G_OBJECT_CLASS(klass)->finalize = orion_app_finalize;
    G_OBJECT_CLASS(klass)->dispose = orion_app_dispose;
    G_APPLICATION_CLASS(klass)->dbus_register = orion_app_dbus_register;
    G_APPLICATION_CLASS(klass)->dbus_unregister = orion_app_dbus_unregister;
    GTK_APPLICATION_CLASS(klass)->window_added = orion_app_window_added;
}
