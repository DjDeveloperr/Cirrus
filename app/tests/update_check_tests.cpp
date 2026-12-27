#include "util/update_check.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace cirrus::update_check;

namespace {

int g_failures = 0;

#define EXPECT_TRUE(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++g_failures; \
    } \
} while (0)

#define EXPECT_EQ(a, b) do { \
    const auto _va = (a); \
    const auto _vb = (b); \
    if (!(_va == _vb)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); \
        ++g_failures; \
    } \
} while (0)

void test_semver_parsing_and_comparison()
{
    const SemVer v1 = parse_semver("v0.1.0");
    EXPECT_TRUE(v1.valid);
    EXPECT_EQ(v1.major, 0);
    EXPECT_EQ(v1.minor, 1);
    EXPECT_EQ(v1.patch, 0);
    EXPECT_TRUE(v1.prerelease.empty());

    const SemVer v2 = parse_semver("0.2.0-beta.2+build42");
    EXPECT_TRUE(v2.valid);
    EXPECT_EQ(v2.major, 0);
    EXPECT_EQ(v2.minor, 2);
    EXPECT_EQ(v2.patch, 0);
    EXPECT_EQ(v2.prerelease, std::string("beta.2"));

    EXPECT_TRUE(is_newer_version("0.1.0", "v0.1.1"));
    EXPECT_TRUE(is_newer_version("0.1.0", "0.2.0-rc.1"));
    EXPECT_TRUE(is_newer_version("0.2.0-rc.1", "0.2.0"));
    EXPECT_TRUE(is_newer_version("0.2.0-beta.2", "0.2.0-beta.10"));
    EXPECT_TRUE(!is_newer_version("0.1.0", "v0.1.0"));
    EXPECT_TRUE(!is_newer_version("0.2.0", "0.1.9"));
    EXPECT_TRUE(!is_newer_version("0.2.0", "0.2.0-rc.1"));
    EXPECT_TRUE(!parse_semver("not-a-version").valid);
}

void test_github_releases_json_parsing()
{
    constexpr const char* kPayload = R"json([
      {
        "tag_name": "v0.3.0",
        "name": "Draft Future Release",
        "draft": true,
        "prerelease": false,
        "html_url": "https://github.com/DjDeveloperr/Cirrus/releases/tag/v0.3.0",
        "body": "Should be skipped",
        "assets": []
      },
      {
        "tag_name": "v0.2.0-rc.1",
        "name": "Cirrus 0.2.0 RC 1",
        "draft": false,
        "prerelease": true,
        "html_url": "https://github.com/DjDeveloperr/Cirrus/releases/tag/v0.2.0-rc.1",
        "body": "## Highlights\r\n- Faster Liquid Glass\n- \"Quoted\" item",
        "assets": [
          {
            "name": "cirrus-0.2.0-rc.1-linux-x86_64.flatpak",
            "browser_download_url": "https://example.invalid/x86_64.flatpak"
          },
          {
            "name": "cirrus-0.2.0-rc.1-linux-arm64.flatpak",
            "browser_download_url": "https://example.invalid/arm64.flatpak"
          },
          {
            "name": "cirrus-0.2.0-rc.1-linux-x86_64.tar.gz",
            "browser_download_url": "https://example.invalid/x86_64.tar.gz"
          },
          {
            "name": "cirrus-0.2.0-rc.1-linux-arm64.tar.gz",
            "browser_download_url": "https://example.invalid/arm64.tar.gz"
          }
        ]
      },
      {
        "tag_name": "v0.1.0",
        "name": "Cirrus 0.1.0",
        "draft": false,
        "prerelease": false,
        "html_url": "https://github.com/DjDeveloperr/Cirrus/releases/tag/v0.1.0",
        "body": "Initial release",
        "assets": []
      }
    ])json";

    // Including prereleases picks v0.2.0-rc.1 (and skips draft v0.3.0)
    const auto with_pre = parse_latest_github_release(kPayload, true);
    EXPECT_TRUE(with_pre.has_value());
    EXPECT_EQ(with_pre->tag_name, std::string("v0.2.0-rc.1"));
    EXPECT_EQ(with_pre->version, std::string("0.2.0-rc.1"));
    EXPECT_TRUE(with_pre->prerelease);
    EXPECT_EQ(with_pre->assets.size(), size_t{4});
    EXPECT_TRUE(with_pre->body.find("\"Quoted\"") != std::string::npos);

    // Asset selection per arch + packaging mode
    EXPECT_EQ(
        select_best_download_url(*with_pre, "arm64", true),
        std::string("https://example.invalid/arm64.flatpak"));
    EXPECT_EQ(
        select_best_download_url(*with_pre, "arm64", false),
        std::string("https://example.invalid/arm64.tar.gz"));
    EXPECT_EQ(
        select_best_download_url(*with_pre, "x86_64", true),
        std::string("https://example.invalid/x86_64.flatpak"));
    EXPECT_EQ(
        select_best_download_url(*with_pre, "x86_64", false),
        std::string("https://example.invalid/x86_64.tar.gz"));

    // Stable-only mode skips v0.2.0-rc.1 and picks v0.1.0
    const auto stable_only = parse_latest_github_release(kPayload, false);
    EXPECT_TRUE(stable_only.has_value());
    EXPECT_EQ(stable_only->tag_name, std::string("v0.1.0"));
    EXPECT_EQ(
        select_best_download_url(*stable_only, "x86_64", false),
        std::string("https://github.com/DjDeveloperr/Cirrus/releases/tag/v0.1.0"));
}

} // namespace

int main()
{
    test_semver_parsing_and_comparison();
    test_github_releases_json_parsing();
    if (g_failures > 0) {
        std::fprintf(stderr, "%d test assertions failed.\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("All cirrus_update_check_tests passed!\n");
    return EXIT_SUCCESS;
}
