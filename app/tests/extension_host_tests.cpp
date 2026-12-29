#include "window/orion_webview_tabview_widgets/scripts/store_install_scripts.h"
#include "platform/linux_notification_provider.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void
check(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << std::endl;
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

std::string
to_lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void
test_store_install_script_invariants()
{
    const std::string js = orion::gtk::get_store_install_script();
    CHECK(!js.empty());
    CHECK(js.find("chromewebstore.google.com") != std::string::npos);
    CHECK(js.find("addons.mozilla.org") != std::string::npos);
    CHECK(js.find("orionStoreInstall") != std::string::npos);
    CHECK(js.find("Add to Cirrus") != std::string::npos);

    const std::string lower = to_lower(js);
    CHECK(lower.find("linear-gradient") == std::string::npos);
    CHECK(lower.find("radial-gradient") == std::string::npos);
    CHECK(lower.find("conic-gradient") == std::string::npos);
    CHECK(lower.find("tahoe") == std::string::npos);
}

void
test_linux_notification_provider_lifecycle()
{
    // Safe construction, show/clear without a live CoreApi or session bus, and clean teardown.
    cirrus::LinuxNotificationProvider provider(nullptr);
    orion::NotificationRequest notification{};
    notification.source = orion::NotificationSource::Extension;
    notification.source_id = "cirrus-test-ext";
    notification.notification_id = "cirrus-test-notif-1";
    notification.type = "basic";
    notification.title = "Extension Test";
    notification.message = "Notification test payload";
    (void)provider.show(notification);
    (void)provider.clear(
        orion::NotificationSource::Extension,
        notification.source_id,
        notification.notification_id);
}

} // namespace

int
main()
{
    test_store_install_script_invariants();
    test_linux_notification_provider_lifecycle();

    if (g_failures != 0) {
        std::cerr << g_failures << " extension host test(s) FAILED." << std::endl;
        return 1;
    }
    std::cout << "All cirrus_extension_host_tests PASSED." << std::endl;
    return 0;
}
