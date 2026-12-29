#include "util/activity_monitor_reporter.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#define CHECK(expr)                                                                            \
    do {                                                                                       \
        if (!(expr)) {                                                                         \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            std::abort();                                                                      \
        }                                                                                      \
    } while (0)

namespace {

using namespace cirrus::activity_monitor;

void
test_cmdline_parser()
{
    const std::string valid = std::string("/usr/libexec/webkitgtk-6.0/WebKitWebProcess") +
                              '\0' + "24" + '\0' + "183" + '\0';
    CHECK(parse_webkit_process_id_from_cmdline(valid) == 24ULL);

    const std::string trailing_no_nul = std::string("WebKitWebProcess") + '\0' + "9001";
    CHECK(parse_webkit_process_id_from_cmdline(trailing_no_nul) == 9001ULL);

    const std::string non_numeric = std::string("WebKitWebProcess") + '\0' + "--flag" + '\0';
    CHECK(parse_webkit_process_id_from_cmdline(non_numeric) == 0ULL);

    const std::string missing_arg1 = std::string("WebKitWebProcess") + '\0';
    CHECK(parse_webkit_process_id_from_cmdline(missing_arg1) == 0ULL);

    CHECK(parse_webkit_process_id_from_cmdline("") == 0ULL);
}

void
test_host_extraction()
{
    CHECK(extract_http_host("https://github.com/DjDeveloperr/ActivityMonitor") == "github.com");
    CHECK(extract_http_host("HTTP://Example.COM:8080/path?q=1#top") == "example.com");
    CHECK(extract_http_host("https://user:pass@Sub.Domain.org/page") == "sub.domain.org");
    CHECK(extract_http_host("http://[::1]:3000/test") == "[::1]");
    CHECK(extract_http_host("about:blank").empty());
    CHECK(extract_http_host("orion://newtab").empty());
    CHECK(extract_http_host("file:///home/dj/index.html").empty());
    CHECK(extract_http_host("javascript:alert(1)").empty());
    CHECK(extract_http_host("").empty());
}

void
test_json_escaping()
{
    CHECK(json_escape("plain text") == "plain text");
    CHECK(json_escape("a\"b\\c\nd\te\r\x01") == "a\\\"b\\\\c\\nd\\te\\r\\u0001");
    CHECK(json_escape("Title \xe2\x80\x94 Cirrus") == "Title \xe2\x80\x94 Cirrus");
}

void
test_report_json_single_and_multi_tab()
{
    std::vector<TabSnapshot> tabs;
    tabs.push_back(TabSnapshot{
        .webkit_process_id = 24,
        .uri = "https://github.com/DjDeveloperr/ActivityMonitor",
        .title = "DjDeveloperr/ActivityMonitor",
        .is_playing_audio = false,
        .is_private = false,
        .is_mapped = true,
        .active_seq = 10,
    });
    tabs.push_back(TabSnapshot{
        .webkit_process_id = 24,
        .uri = "https://github.com/DjDeveloperr/Cirrus",
        .title = "DjDeveloperr/Cirrus",
        .is_playing_audio = true,
        .is_private = false,
        .is_mapped = false,
        .active_seq = 20,
    });
    tabs.push_back(TabSnapshot{
        .webkit_process_id = 7,
        .uri = "orion://newtab",
        .title = "Start Page",
        .is_playing_audio = false,
        .is_private = false,
        .is_mapped = false,
        .active_seq = 5,
    });

    const std::string json = build_report_json(470476, tabs);

    CHECK(json.find("\"owner_pid\":470476") != std::string::npos);
    CHECK(json.find("\"app\":\"Cirrus\"") != std::string::npos);

    // Deterministic ascending order by webkit_process_id (7 before 24).
    const size_t pos7 = json.find("\"webkit_process_id\":7");
    const size_t pos24 = json.find("\"webkit_process_id\":24");
    CHECK(pos7 != std::string::npos);
    CHECK(pos24 != std::string::npos);
    CHECK(pos7 < pos24);

    // Process 7: non-HTTP internal URI uses generic label and omits Host extra.
    CHECK(json.find("\"label\":\"Cirrus Web Content\"") != std::string::npos);

    // Process 24: mapped tab wins for title/url even with lower active_seq; audible ORed; tabs=2.
    CHECK(json.find("\"label\":\"github.com \xe2\x80\x94 Cirrus Web Content\"") != std::string::npos);
    CHECK(json.find("\"title\":\"DjDeveloperr/ActivityMonitor\"") != std::string::npos);
    CHECK(json.find("\"url\":\"https://github.com/DjDeveloperr/ActivityMonitor\"") != std::string::npos);
    CHECK(json.find("\"detail\":\"DjDeveloperr/ActivityMonitor\"") != std::string::npos);
    CHECK(json.find("\"extra\":{\"Host\":\"github.com\"}") != std::string::npos);
    CHECK(json.find("\"tabs\":2") != std::string::npos);
    CHECK(json.find("\"audible\":true") != std::string::npos);
    CHECK(json.find("\"private\":false") != std::string::npos);
}

void
test_private_browsing_redaction()
{
    std::vector<TabSnapshot> tabs;
    tabs.push_back(TabSnapshot{
        .webkit_process_id = 99,
        .uri = "https://secret.example.com/private-doc",
        .title = "Top Secret Title",
        .is_playing_audio = true,
        .is_private = true,
        .is_mapped = true,
        .active_seq = 1,
    });

    const std::string json = build_report_json(12345, tabs);
    CHECK(json.find("\"webkit_process_id\":99") != std::string::npos);
    CHECK(json.find("\"private\":true") != std::string::npos);
    CHECK(json.find("\"audible\":true") != std::string::npos);
    CHECK(json.find("\"tabs\":1") != std::string::npos);
    CHECK(json.find("\"label\":\"Private Browsing \xe2\x80\x94 Cirrus\"") != std::string::npos);

    // Strict privacy invariant: zero leakage of URL, host, title, detail, or extra.
    CHECK(json.find("secret.example.com") == std::string::npos);
    CHECK(json.find("Top Secret Title") == std::string::npos);
    CHECK(json.find("\"title\":") == std::string::npos);
    CHECK(json.find("\"url\":") == std::string::npos);
    CHECK(json.find("\"detail\":") == std::string::npos);
    CHECK(json.find("\"extra\":") == std::string::npos);
}

void
test_atomic_file_lifecycle()
{
    char dir_tmpl[] = "/tmp/cirrus-am-test-XXXXXX";
    char* tmp_root = mkdtemp(dir_tmpl);
    CHECK(tmp_root != nullptr);

    const std::string runtime_dir(tmp_root);
    const uint64_t fake_pid = 424242;
    const std::string payload = build_report_json(fake_pid, {});

    CHECK(write_report_atomically(runtime_dir, fake_pid, payload));

    struct stat dir_st{};
    CHECK(stat((runtime_dir + "/activity-monitor").c_str(), &dir_st) == 0);
    CHECK((dir_st.st_mode & 0777) == 0700);
    CHECK(stat((runtime_dir + "/activity-monitor/processes").c_str(), &dir_st) == 0);
    CHECK((dir_st.st_mode & 0777) == 0700);

    const std::string path = report_file_path(runtime_dir, fake_pid);
    struct stat file_st{};
    CHECK(stat(path.c_str(), &file_st) == 0);
    CHECK((file_st.st_mode & 0777) == 0600);

    std::ifstream ifs(path);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    CHECK(oss.str() == payload);

    // No stray temporary files left behind in processes/.
    size_t entry_count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(runtime_dir + "/activity-monitor/processes")) {
        (void)entry;
        ++entry_count;
    }
    CHECK(entry_count == 1);

    // Clean unlink on shutdown.
    remove_report_file(runtime_dir, fake_pid);
    CHECK(stat(path.c_str(), &file_st) != 0);

    std::error_code ec;
    std::filesystem::remove_all(runtime_dir, ec);
}

} // namespace

int
main()
{
    test_cmdline_parser();
    test_host_extraction();
    test_json_escaping();
    test_report_json_single_and_multi_tab();
    test_private_browsing_redaction();
    test_atomic_file_lifecycle();
    return 0;
}
