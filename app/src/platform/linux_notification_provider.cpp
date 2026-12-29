#include "platform/linux_notification_provider.h"

#include <common/src/log.h>
#include <core/core_api.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace cirrus {
namespace {

constexpr const char* kNotificationsBusName = "org.freedesktop.Notifications";
constexpr const char* kNotificationsObjectPath = "/org/freedesktop/Notifications";
constexpr const char* kNotificationsInterface = "org.freedesktop.Notifications";
constexpr const char* kAppName = "Cirrus";
constexpr const char* kDesktopEntry = "dev.djdeveloperr.Cirrus";
constexpr int kDbusCallTimeoutMs = 5000;

std::string
ensure_valid_utf8(const std::string& input)
{
    if (input.empty()) {
        return {};
    }
    if (g_utf8_validate(input.data(), static_cast<gssize>(input.size()), nullptr)) {
        return input;
    }
    gchar* valid = g_utf8_make_valid(input.data(), static_cast<gssize>(input.size()));
    std::string result = valid ? std::string(valid) : std::string();
    g_free(valid);
    return result;
}

bool
is_local_file_path(const std::string& path, std::string* resolved_path)
{
    if (path.empty()) {
        return false;
    }
    if (path.rfind("http://", 0) == 0 || path.rfind("https://", 0) == 0) {
        return false;
    }
    if (path.rfind("file://", 0) == 0) {
        gchar* filename = g_filename_from_uri(path.c_str(), nullptr, nullptr);
        if (!filename) {
            return false;
        }
        const bool exists = g_file_test(filename, G_FILE_TEST_IS_REGULAR);
        if (exists && resolved_path) {
            *resolved_path = filename;
        }
        g_free(filename);
        return exists;
    }
    if (path.front() == '/' && g_file_test(path.c_str(), G_FILE_TEST_IS_REGULAR)) {
        if (resolved_path) {
            *resolved_path = path;
        }
        return true;
    }
    return false;
}

std::string
format_notification_body(const orion::NotificationRequest& request)
{
    std::string body = request.message;

    if (request.type == "list" && !request.items.empty()) {
        for (const orion::NotificationItemRequest& item : request.items) {
            std::string line;
            if (!item.title.empty() && !item.message.empty()) {
                line = item.title + " — " + item.message;
            } else if (!item.title.empty()) {
                line = item.title;
            } else if (!item.message.empty()) {
                line = item.message;
            }
            if (!line.empty()) {
                if (!body.empty()) {
                    body += '\n';
                }
                body += line;
            }
        }
    }

    if (!request.context_message.empty()) {
        if (!body.empty()) {
            body += '\n';
        }
        body += request.context_message;
    }

    return ensure_valid_utf8(body);
}

guchar
urgency_from_priority(int priority)
{
    if (priority < 0) {
        return 0; // Low
    }
    if (priority > 0) {
        return 2; // Critical
    }
    return 1; // Normal
}

bool
parse_button_index(std::string_view action_key, int* out_index)
{
    constexpr std::string_view kPrefix = "btn_";
    if (!action_key.starts_with(kPrefix)) {
        return false;
    }
    const std::string_view suffix = action_key.substr(kPrefix.size());
    if (suffix.empty()) {
        return false;
    }
    int value = -1;
    const char* begin = suffix.data();
    const char* end = suffix.data() + suffix.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end || value < 0) {
        return false;
    }
    if (out_index) {
        *out_index = value;
    }
    return true;
}

} // namespace

LinuxNotificationProvider::LinuxNotificationProvider(orion::CoreApi* core_api)
    : m_core_api(core_api)
    , m_cancellable(g_cancellable_new())
    , m_lifetime(std::make_shared<LifetimeToken>())
{
}

LinuxNotificationProvider::~LinuxNotificationProvider()
{
    m_lifetime->alive.store(false, std::memory_order_release);
    m_core_api = nullptr;

    if (m_cancellable) {
        g_cancellable_cancel(m_cancellable);
        g_clear_object(&m_cancellable);
    }

    teardown_bus();
}

bool
LinuxNotificationProvider::ensure_bus()
{
    if (m_bus) {
        if (!g_dbus_connection_is_closed(m_bus)) {
            return true;
        }
        teardown_bus();
    }

    if (m_bus_init_failed) {
        return false;
    }

    GError* err = nullptr;
    m_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!m_bus) {
        orion::log_warning(
            "notifications: failed to connect to D-Bus session bus: %s",
            err ? err->message : "unknown error");
        g_clear_error(&err);
        m_bus_init_failed = true;
        return false;
    }

    m_action_invoked_sub_id = g_dbus_connection_signal_subscribe(
        m_bus,
        kNotificationsBusName,
        kNotificationsInterface,
        "ActionInvoked",
        kNotificationsObjectPath,
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        &LinuxNotificationProvider::on_dbus_signal,
        this,
        nullptr);

    m_notification_closed_sub_id = g_dbus_connection_signal_subscribe(
        m_bus,
        kNotificationsBusName,
        kNotificationsInterface,
        "NotificationClosed",
        kNotificationsObjectPath,
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        &LinuxNotificationProvider::on_dbus_signal,
        this,
        nullptr);

    return true;
}

void
LinuxNotificationProvider::teardown_bus()
{
    if (m_bus) {
        if (m_action_invoked_sub_id != 0) {
            g_dbus_connection_signal_unsubscribe(m_bus, m_action_invoked_sub_id);
            m_action_invoked_sub_id = 0;
        }
        if (m_notification_closed_sub_id != 0) {
            g_dbus_connection_signal_unsubscribe(m_bus, m_notification_closed_sub_id);
            m_notification_closed_sub_id = 0;
        }
        g_clear_object(&m_bus);
    } else {
        m_action_invoked_sub_id = 0;
        m_notification_closed_sub_id = 0;
    }
}

void
LinuxNotificationProvider::close_dbus_notification(uint32_t dbus_id)
{
    if (dbus_id == 0 || !m_bus || g_dbus_connection_is_closed(m_bus)) {
        return;
    }

    g_dbus_connection_call(
        m_bus,
        kNotificationsBusName,
        kNotificationsObjectPath,
        kNotificationsInterface,
        "CloseNotification",
        g_variant_new("(u)", static_cast<guint32>(dbus_id)),
        nullptr,
        G_DBUS_CALL_FLAGS_NONE,
        kDbusCallTimeoutMs,
        m_cancellable,
        nullptr,
        nullptr);
}

void
LinuxNotificationProvider::dispatch_event(orion::NotificationEvent event)
{
    if (!m_core_api) {
        return;
    }

    GMainContext* default_ctx = g_main_context_default();
    if (g_main_context_is_owner(default_ctx)) {
        m_core_api->notification_event().notify(std::move(event));
        return;
    }

    auto* ctx = new DispatchEventContext{
        .provider = this,
        .lifetime = m_lifetime,
        .event = std::move(event),
    };
    g_main_context_invoke_full(
        default_ctx,
        G_PRIORITY_DEFAULT,
        &LinuxNotificationProvider::on_dispatch_idle,
        ctx,
        nullptr);
}

gboolean
LinuxNotificationProvider::on_dispatch_idle(gpointer user_data)
{
    std::unique_ptr<DispatchEventContext> ctx(static_cast<DispatchEventContext*>(user_data));
    if (!ctx || !ctx->lifetime || !ctx->lifetime->alive.load(std::memory_order_acquire)) {
        return G_SOURCE_REMOVE;
    }
    if (ctx->provider && ctx->provider->m_core_api) {
        ctx->provider->m_core_api->notification_event().notify(std::move(ctx->event));
    }
    return G_SOURCE_REMOVE;
}

orion::Error
LinuxNotificationProvider::show(const orion::NotificationRequest& request)
{
    if (!ensure_bus()) {
        return MAKE_ERROR(orion::ErrorCode::io, "D-Bus session bus is unavailable");
    }

    const NotificationKey key{
        .source = request.source,
        .source_id = request.source_id,
        .notification_id = request.notification_id,
    };

    uint32_t replaces_id = 0;
    if (const auto it = m_key_to_id.find(key); it != m_key_to_id.end()) {
        replaces_id = it->second;
    }

    const uint64_t generation = m_next_generation++;
    m_active_generations[key] = generation;

    const std::string app_icon = request.icon_path.empty()
        ? std::string(kDesktopEntry)
        : ensure_valid_utf8(request.icon_path);
    const std::string summary = ensure_valid_utf8(request.title);
    const std::string body = format_notification_body(request);

    GVariantBuilder actions_builder;
    g_variant_builder_init(&actions_builder, G_VARIANT_TYPE("as"));
    g_variant_builder_add(&actions_builder, "s", "default");
    g_variant_builder_add(&actions_builder, "s", "Open");

    for (size_t i = 0; i < request.buttons.size(); ++i) {
        const std::string action_id = "btn_" + std::to_string(i);
        const std::string label = ensure_valid_utf8(request.buttons[i].title);
        g_variant_builder_add(&actions_builder, "s", action_id.c_str());
        g_variant_builder_add(&actions_builder, "s", label.c_str());
    }

    GVariantBuilder hints_builder;
    g_variant_builder_init(&hints_builder, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(
        &hints_builder, "{sv}", "urgency",
        g_variant_new_byte(urgency_from_priority(request.priority)));
    g_variant_builder_add(
        &hints_builder, "{sv}", "desktop-entry",
        g_variant_new_string(kDesktopEntry));

    std::string local_image_path;
    if (is_local_file_path(request.image_path, &local_image_path)) {
        const std::string valid_image_path = ensure_valid_utf8(local_image_path);
        g_variant_builder_add(
            &hints_builder, "{sv}", "image-path",
            g_variant_new_string(valid_image_path.c_str()));
    }

    if (request.silent) {
        g_variant_builder_add(
            &hints_builder, "{sv}", "suppress-sound",
            g_variant_new_boolean(TRUE));
    }

    if (request.progress.has_value()) {
        const gint32 progress = static_cast<gint32>(std::clamp(*request.progress, 0, 100));
        g_variant_builder_add(
            &hints_builder, "{sv}", "value",
            g_variant_new_int32(progress));
    }

    const gint32 expire_timeout = request.require_interaction ? 0 : -1;

    GVariant* params = g_variant_new(
        "(susssasa{sv}i)",
        kAppName,
        static_cast<guint32>(replaces_id),
        app_icon.c_str(),
        summary.c_str(),
        body.c_str(),
        &actions_builder,
        &hints_builder,
        expire_timeout);

    auto* ctx = new NotifyCallContext{
        .provider = this,
        .lifetime = m_lifetime,
        .key = key,
        .generation = generation,
    };

    g_dbus_connection_call(
        m_bus,
        kNotificationsBusName,
        kNotificationsObjectPath,
        kNotificationsInterface,
        "Notify",
        params,
        G_VARIANT_TYPE("(u)"),
        G_DBUS_CALL_FLAGS_NONE,
        kDbusCallTimeoutMs,
        m_cancellable,
        &LinuxNotificationProvider::on_notify_finished,
        ctx);

    return OK;
}

orion::Error
LinuxNotificationProvider::clear(
    orion::NotificationSource source,
    const std::string& source_id,
    const std::string& notification_id)
{
    const NotificationKey key{
        .source = source,
        .source_id = source_id,
        .notification_id = notification_id,
    };

    m_active_generations.erase(key);

    const auto it = m_key_to_id.find(key);
    if (it == m_key_to_id.end()) {
        return OK;
    }

    const uint32_t dbus_id = it->second;
    m_key_to_id.erase(it);
    m_id_to_key.erase(dbus_id);

    close_dbus_notification(dbus_id);
    return OK;
}

void
LinuxNotificationProvider::on_notify_finished(
    GObject* source_object,
    GAsyncResult* res,
    gpointer user_data)
{
    std::unique_ptr<NotifyCallContext> ctx(static_cast<NotifyCallContext*>(user_data));

    GError* err = nullptr;
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source_object), res, &err);

    if (!ctx || !ctx->lifetime || !ctx->lifetime->alive.load(std::memory_order_acquire)) {
        if (reply) {
            g_variant_unref(reply);
        }
        g_clear_error(&err);
        return;
    }

    LinuxNotificationProvider* self = ctx->provider;

    if (err) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            orion::log_warning("notifications: Notify D-Bus call failed: %s", err->message);
        }
        g_clear_error(&err);
        return;
    }

    if (!reply) {
        return;
    }

    guint32 dbus_id = 0;
    g_variant_get(reply, "(u)", &dbus_id);
    g_variant_unref(reply);

    if (dbus_id == 0) {
        return;
    }

    const auto gen_it = self->m_active_generations.find(ctx->key);
    if (gen_it == self->m_active_generations.end()) {
        // Notification was cleared while Notify was still in flight.
        self->close_dbus_notification(dbus_id);
        return;
    }
    if (gen_it->second != ctx->generation) {
        // Superseded by a newer show() call for the same key.
        return;
    }

    if (const auto old_it = self->m_key_to_id.find(ctx->key);
        old_it != self->m_key_to_id.end() && old_it->second != dbus_id) {
        self->m_id_to_key.erase(old_it->second);
    }

    self->m_key_to_id[ctx->key] = dbus_id;
    self->m_id_to_key[dbus_id] = ctx->key;

    orion::NotificationEvent ev;
    ev.type = orion::NotificationEventType::Shown;
    ev.source = ctx->key.source;
    ev.source_id = ctx->key.source_id;
    ev.notification_id = ctx->key.notification_id;
    self->dispatch_event(std::move(ev));
}

void
LinuxNotificationProvider::on_dbus_signal(
    GDBusConnection* connection,
    const gchar* sender_name,
    const gchar* object_path,
    const gchar* interface_name,
    const gchar* signal_name,
    GVariant* parameters,
    gpointer user_data)
{
    auto* self = static_cast<LinuxNotificationProvider*>(user_data);
    if (!self || !signal_name || !parameters) {
        return;
    }

    if (std::strcmp(signal_name, "ActionInvoked") == 0) {
        if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(us)"))) {
            return;
        }
        guint32 id = 0;
        const gchar* action_key = nullptr;
        g_variant_get(parameters, "(u&s)", &id, &action_key);
        self->handle_action_invoked(id, action_key);
    } else if (std::strcmp(signal_name, "NotificationClosed") == 0) {
        if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(uu)"))) {
            return;
        }
        guint32 id = 0;
        guint32 reason = 0;
        g_variant_get(parameters, "(uu)", &id, &reason);
        self->handle_notification_closed(id, reason);
    }
}

void
LinuxNotificationProvider::handle_action_invoked(uint32_t dbus_id, const char* action_key)
{
    if (!action_key) {
        return;
    }

    const auto it = m_id_to_key.find(dbus_id);
    if (it == m_id_to_key.end()) {
        return;
    }

    const NotificationKey key = it->second;
    const std::string_view action(action_key);

    orion::NotificationEvent ev;
    ev.source = key.source;
    ev.source_id = key.source_id;
    ev.notification_id = key.notification_id;

    if (action == "default") {
        ev.type = orion::NotificationEventType::Clicked;
        dispatch_event(std::move(ev));
        return;
    }

    int button_index = -1;
    if (parse_button_index(action, &button_index)) {
        ev.type = orion::NotificationEventType::ButtonClicked;
        ev.button_index = button_index;
        dispatch_event(std::move(ev));
    }
}

void
LinuxNotificationProvider::handle_notification_closed(uint32_t dbus_id, uint32_t reason)
{
    const auto it = m_id_to_key.find(dbus_id);
    if (it == m_id_to_key.end()) {
        return;
    }

    const NotificationKey key = it->second;
    m_id_to_key.erase(it);

    if (const auto key_it = m_key_to_id.find(key);
        key_it != m_key_to_id.end() && key_it->second == dbus_id) {
        m_key_to_id.erase(key_it);
        m_active_generations.erase(key);
    }

    orion::NotificationEvent ev;
    ev.type = orion::NotificationEventType::Closed;
    ev.source = key.source;
    ev.source_id = key.source_id;
    ev.notification_id = key.notification_id;
    ev.by_user = (reason == 2); // 2 = dismissed by user per freedesktop.org spec
    dispatch_event(std::move(ev));
}

} // namespace cirrus
