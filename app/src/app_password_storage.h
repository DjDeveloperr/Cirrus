#pragma once

#include <core/password_storage.h>

#include <string>

namespace orion {

struct IcpWriteOutcome {
    bool handled = false;
    bool ok = false;
    bool already_exists = false;
    PasswordItemId existing_id{0};
    std::string error;
};

PasswordStorage* app_password_storage();
void invalidate_icp_password_cache();

bool is_icp_password_id(PasswordItemId id);
bool is_icp_keychain_write_ready();
std::string extract_icp_domain(const std::string& url_or_domain);

IcpWriteOutcome save_password_to_icloud(
    const std::string& url,
    const std::string& username,
    const std::string& password,
    bool update_existing = false);

IcpWriteOutcome update_icloud_password(
    PasswordItemId id,
    const std::string& new_password);

} // namespace orion
