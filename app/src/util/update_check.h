#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cirrus::update_check {

inline constexpr const char* kGithubReleasesApiUrl =
    "https://api.github.com/repos/DjDeveloperr/Cirrus/releases?per_page=10";
inline constexpr const char* kGithubReleasesPageUrl =
    "https://github.com/DjDeveloperr/Cirrus/releases";

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::string prerelease;
    bool valid = false;
};

struct ReleaseAsset {
    std::string name;
    std::string download_url;
};

struct ReleaseInfo {
    std::string tag_name;
    std::string version;
    std::string name;
    std::string body;
    std::string html_url;
    bool prerelease = false;
    bool draft = false;
    std::vector<ReleaseAsset> assets;
};

SemVer parse_semver(std::string_view input);

// Returns <0 if a < b, 0 if a == b, >0 if a > b (SemVer 2.0 precedence).
int compare_semver(const SemVer& a, const SemVer& b);

bool is_newer_version(std::string_view current_version, std::string_view candidate_version);

// Parses a GitHub Releases API JSON array (or single release object) and selects
// the highest-version non-draft release.
std::optional<ReleaseInfo> parse_latest_github_release(
    std::string_view json, bool include_prereleases);

// Picks the best matching download URL for the given CPU arch ("x86_64" / "arm64")
// and packaging format (Flatpak vs native tarball), falling back to html_url.
std::string select_best_download_url(
    const ReleaseInfo& release, std::string_view arch, bool prefer_flatpak);

// Returns the current build architecture string ("x86_64", "arm64", etc.).
const char* current_arch_name();

} // namespace cirrus::update_check
