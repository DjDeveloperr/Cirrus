#pragma once

#include <core/notification_provider.h>

#include <gio/gio.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>

namespace orion {
class CoreApi;
}

namespace cirrus {

class LinuxNotificationProvider final : public orion::NotificationProvider {
public:
    explicit LinuxNotificationProvider(orion::CoreApi* core_api);
    ~LinuxNotificationProvider() override;

    LinuxNotificationProvider(const LinuxNotificationProvider&) = delete;
    LinuxNotificationProvider& operator=(const LinuxNotificationProvider&) = delete;
    LinuxNotificationProvider(LinuxNotificationProvider&&) = delete;
    LinuxNotificationProvider& operator=(LinuxNotificationProvider&&) = delete;

    orion::Error show(const orion::NotificationRequest& request) override;
    orion::Error clear(
        orion::NotificationSource source,
        const std::string& source_id,
        const std::string& notification_id) override;

private:
    struct NotificationKey {
        orion::NotificationSource source = orion::NotificationSource::Extension;
        std::string source_id;
        std::string notification_id;

        auto operator<=>(const NotificationKey&) const = default;
    };

    struct LifetimeToken {
        std::atomic<bool> alive{true};
    };

    struct NotifyCallContext {
        LinuxNotificationProvider* provider = nullptr;
        std::shared_ptr<LifetimeToken> lifetime;
        NotificationKey key;
        uint64_t generation = 0;
    };

    struct DispatchEventContext {
        LinuxNotificationProvider* provider = nullptr;
        std::shared_ptr<LifetimeToken> lifetime;
        orion::NotificationEvent event;
    };

    bool ensure_bus();
    void teardown_bus();
    void close_dbus_notification(uint32_t dbus_id);
    void dispatch_event(orion::NotificationEvent event);

    void handle_action_invoked(uint32_t dbus_id, const char* action_key);
    void handle_notification_closed(uint32_t dbus_id, uint32_t reason);

    static void on_dbus_signal(
        GDBusConnection* connection,
        const gchar* sender_name,
        const gchar* object_path,
        const gchar* interface_name,
        const gchar* signal_name,
        GVariant* parameters,
        gpointer user_data);

    static void on_notify_finished(
        GObject* source_object,
        GAsyncResult* res,
        gpointer user_data);

    static gboolean on_dispatch_idle(gpointer user_data);

    orion::CoreApi* m_core_api = nullptr;
    GDBusConnection* m_bus = nullptr;
    GCancellable* m_cancellable = nullptr;
    guint m_action_invoked_sub_id = 0;
    guint m_notification_closed_sub_id = 0;
    bool m_bus_init_failed = false;

    std::shared_ptr<LifetimeToken> m_lifetime;
    uint64_t m_next_generation = 1;

    std::unordered_map<uint32_t, NotificationKey> m_id_to_key;
    std::map<NotificationKey, uint32_t> m_key_to_id;
    std::map<NotificationKey, uint64_t> m_active_generations;
};

} // namespace cirrus
