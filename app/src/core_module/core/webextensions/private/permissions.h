#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <common/src/coroutine.h>
#include <core/core_api.h>

namespace WebExtensions {

class WebExtension;
class WebExtensionsRuntimeImpl;

class PermissionsImpl : public v2::Permissions {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    async_task<void> load_extension(const std::string& extension_id);
    void clear_extension(const std::string& extension_id);
    void clear_all();

    std::vector<std::string> effective_permissions_for(const std::string& extension_id) const;

    void getAll(v2::Promise<v2::PermissionSet> promise) override;
    void contains(v2::Promise<bool> promise, const v2::PermissionSet& permissions) override;
    void request(v2::Promise<bool> promise, const v2::PermissionSet& permissions) override;
    void remove(v2::Promise<bool> promise, const v2::PermissionSet& permissions) override;
    void addHostAccessRequest(
        v2::Promise<void> promise, const v2::HostAccessRequest& request) override;
    void removeHostAccessRequest(
        v2::Promise<void> promise, const v2::HostAccessRequest& request) override;

private:
    struct OptionalGrants {
        std::set<std::string> permissions;
        std::set<std::string> origins;
    };

    std::shared_ptr<WebExtension> extension_for(const std::string& extension_id) const;
    v2::PermissionSetStorage required_permissions_for(const std::string& extension_id) const;
    v2::PermissionSetStorage active_permissions_for(const std::string& extension_id) const;
    OptionalGrants declared_optional_for(const WebExtension& extension) const;
    void persist_optional_grants(const std::string& extension_id);

    static bool origin_covered_by(const std::set<std::string>& allowed_origins, const std::string& requested);
    static bool contains_all(
        const v2::PermissionSetStorage& active, const v2::PermissionSet& requested);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, OptionalGrants> m_optional_grants;
};

} // namespace WebExtensions
