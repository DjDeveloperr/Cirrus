#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include <core/dto/profile_dto.h>

#include "ref_util.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif


namespace orion {

// Maximum allowed size (50 MiB) for downloaded custom filter list files.
inline constexpr uint64_t kMaxFilterListBytes = 50ULL * 1024ULL * 1024ULL;

// Sanitizes an untrusted filename (e.g. from Content-Disposition or URL path)
// into a safe single path component (no slashes, control chars, or leading dots).
std::string sanitize_download_filename(std::string_view raw);

// Verifies that `candidate` is not a symlink and resolves directly inside `base_dir`.
bool is_download_target_contained(const std::filesystem::path& base_dir, const std::filesystem::path& candidate);

// Validates that a filter list URL uses http:// or https:// and does not target
// loopback, unspecified, or link-local/metadata addresses.
bool is_allowed_filter_list_url(std::string_view url);

// Returns a user-private temporary directory (mode 0700) under the user cache dir.
std::filesystem::path get_private_temp_dir();

//bool for whether is successful, path to download to if successful, pointer to the object that is holding this file open
typedef std::function<void(bool, std::filesystem::path)> DownloadDestinationCallback;

//asynchronously calls this callback with a full path, inluding filename
//will always call callback even on failure
void get_download_destination(orion::ProfileId id, std::string recommended_filename, DownloadDestinationCallback&& cb);


#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

//attempts to hijack standard http downloads to allow download pausing/continuation
void on_download_started(WebKitNetworkSession* self, WebKitDownload* download, orion::ProfileId* profile_id);

#endif

} // namespace orion