#include <webkit/webkit-web-process-extension.h>

#include <cstdint>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>

namespace {

constexpr const char* kProcessMapMessageName = "cirrus-web-process-map";

uint64_t g_webkit_process_id = 0;

uint64_t
parse_webkit_process_id_from_self_cmdline() noexcept
{
    const int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }

    char buf[4096];
    const ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) {
        return 0;
    }

    const std::string_view data(buf, static_cast<size_t>(n));
    const size_t first_nul = data.find('\0');
    if (first_nul == std::string_view::npos || first_nul + 1 >= data.size()) {
        return 0;
    }

    const size_t second_nul = data.find('\0', first_nul + 1);
    const std::string_view arg1 = (second_nul == std::string_view::npos)
        ? data.substr(first_nul + 1)
        : data.substr(first_nul + 1, second_nul - (first_nul + 1));

    if (arg1.empty()) {
        return 0;
    }

    uint64_t value = 0;
    for (char ch : arg1) {
        if (ch < '0' || ch > '9') {
            return 0;
        }
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (value > (UINT64_MAX - digit) / 10ULL) {
            return 0;
        }
        value = value * 10ULL + digit;
    }
    return value;
}

void
on_page_created(WebKitWebProcessExtension* extension,
                WebKitWebPage* web_page,
                gpointer /*user_data*/)
{
    if (!extension || !web_page || g_webkit_process_id == 0) {
        return;
    }

    const guint64 page_id = webkit_web_page_get_id(web_page);
    if (page_id == 0) {
        return;
    }

    GVariant* params = g_variant_new(
        "(tt)",
        static_cast<guint64>(g_webkit_process_id),
        page_id);
    WebKitUserMessage* message = webkit_user_message_new(kProcessMapMessageName, params);
    g_object_ref_sink(message);
    webkit_web_process_extension_send_message_to_context(
        extension,
        message,
        nullptr,
        nullptr,
        nullptr);
    g_object_unref(message);
}

} // namespace

extern "C" G_MODULE_EXPORT void
webkit_web_process_extension_initialize_with_user_data(
    WebKitWebProcessExtension* extension,
    const GVariant* /*user_data*/)
{
    static bool initialized = false;
    if (initialized || !extension) {
        return;
    }
    initialized = true;

    g_webkit_process_id = parse_webkit_process_id_from_self_cmdline();
    if (g_webkit_process_id == 0) {
        return;
    }

    g_signal_connect(extension, "page-created", G_CALLBACK(on_page_created), nullptr);
}
