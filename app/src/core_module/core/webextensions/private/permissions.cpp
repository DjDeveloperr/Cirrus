#include <algorithm>
#include <set>

#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/private/extra_apis.h>
#include <core/webextensions/private/permissions.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>
#include <rfl/json.hpp>

namespace WebExtensions {
namespace {

constexpr const char* kPermissionsStorageId = "__internal_permissions";
constexpr const char* kOptionalGrantsKey = "optional_grants";

struct DataCollectionPermissions {
    std::optional<std::vector<std::string>> required;
};

struct FirefoxSpecificSettings {
    std::optional<DataCollectionPermissions> data_collection_permissions;
};

struct BrowserSpecificSettings {
    std::optional<FirefoxSpecificSettings> gecko;
};

struct PermissionManifest {
    std::optional<std::vector<std::string>> host_permissions;
    std::optional<std::vector<std::string>> optional_permissions;
    std::optional<std::vector<std::string>> optional_host_permissions;
    std::optional<BrowserSpecificSettings> browser_specific_settings;
};

struct PersistedOptionalGrants {
    std::vector<std::string> permissions;
    std::vector<std::string> origins;
};

bool
is_origin_permission(const std::string& permission)
{
    return permission == "<all_urls>" || permission.find("://") != std::string::npos;
}

std::vector<std::string>
sorted_values(const std::set<std::string>& values)
{
    return {values.begin(), values.end()};
}

std::optional<PermissionManifest>
parse_permission_manifest(const WebExtension& extension)
{
    const auto manifest_data = extension.resources().data_for_path("manifest.json");
    if(!manifest_data) {
        return std::nullopt;
    }
    const std::string manifest_json = strip_utf8_bom(std::string_view(
        reinterpret_cast<const char*>(manifest_data->data), manifest_data->datalen));
    auto parsed = rfl::json::read<PermissionManifest>(manifest_json);
    if(!parsed) {
        return std::nullopt;
    }
    return std::move(*parsed);
}

} // namespace

void
PermissionsImpl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

async_task<void>
PermissionsImpl::load_extension(const std::string& extension_id)
{
    auto profile_world = m_profile_world;
    auto world = profile_world.lock();
    if(!world) co_return;
    orion::ExtensionStorageAreas::GetQuery query;
    query.extension_id = orion::ExtensionId(extension_id);
    query.storage_id = kPermissionsStorageId;
    query.key_values.push_back({.key = kOptionalGrantsKey, .value = std::nullopt});
    auto* api = &world->core_api();
    world.reset();

    const auto reply = co_await async(
        invoke(api, &orion::CoreApi::extension_storage_areas_get), query);
    world = profile_world.lock();
    auto* runtime = world
        ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime())
        : nullptr;
    if(!runtime || reply.err) {
        co_return;
    }
    auto* self = static_cast<PermissionsImpl*>(runtime);
    for(const auto& kv : reply.key_values) {
        if(kv.key != kOptionalGrantsKey || !kv.value || kv.value->empty()) {
            continue;
        }
        if(auto parsed = rfl::json::read<PersistedOptionalGrants>(*kv.value)) {
            OptionalGrants grants;
            grants.permissions.insert(parsed->permissions.begin(), parsed->permissions.end());
            grants.origins.insert(parsed->origins.begin(), parsed->origins.end());
            if(grants.permissions.empty() && grants.origins.empty()) {
                self->m_optional_grants.erase(extension_id);
            } else {
                self->m_optional_grants[extension_id] = std::move(grants);
            }
        }
    }
    co_return;
}

void
PermissionsImpl::clear_extension(const std::string& extension_id)
{
    m_optional_grants.erase(extension_id);
}

void
PermissionsImpl::clear_all()
{
    m_optional_grants.clear();
}

std::vector<std::string>
PermissionsImpl::effective_permissions_for(const std::string& extension_id) const
{
    auto extension = extension_for(extension_id);
    if(!extension) {
        return {};
    }
    std::vector<std::string> result = extension->permissions();
    std::set<std::string> seen(result.begin(), result.end());
    if(auto it = m_optional_grants.find(extension_id); it != m_optional_grants.end()) {
        for(const auto& perm : it->second.permissions) {
            if(seen.insert(perm).second) {
                result.push_back(perm);
            }
        }
        for(const auto& origin : it->second.origins) {
            if(seen.insert(origin).second) {
                result.push_back(origin);
            }
        }
    }
    return result;
}

void
PermissionsImpl::persist_optional_grants(const std::string& extension_id)
{
    auto world = m_profile_world.lock();
    if(!world) return;

    auto it = m_optional_grants.find(extension_id);
    if(it == m_optional_grants.end()
        || (it->second.permissions.empty() && it->second.origins.empty())) {
        orion::ExtensionStorageAreas::ClearQuery clear_query;
        clear_query.extension_id = orion::ExtensionId(extension_id);
        clear_query.storage_id = kPermissionsStorageId;
        world->core_api().extension_storage_areas_clear(
            std::move(clear_query),
            [](orion::ExtensionStorageAreas::MutationReply) {});
        return;
    }

    PersistedOptionalGrants payload;
    payload.permissions = sorted_values(it->second.permissions);
    payload.origins = sorted_values(it->second.origins);

    orion::ExtensionStorageAreas::SetQuery set_query;
    set_query.extension_id = orion::ExtensionId(extension_id);
    set_query.storage_id = kPermissionsStorageId;
    set_query.key_values.push_back({
        .key = kOptionalGrantsKey,
        .value = rfl::json::write(payload),
    });
    world->core_api().extension_storage_areas_set(
        std::move(set_query),
        [](orion::ExtensionStorageAreas::MutationReply) {});
}

void
PermissionsImpl::getAll(v2::Promise<v2::PermissionSet> promise)
{
    if(!extension_for(promise.extension_id())) {
        promise.reject("No extension with id " + promise.extension_id());
        return;
    }
    const v2::PermissionSetStorage permissions = active_permissions_for(promise.extension_id());
    const v2::PermissionSet permissions_view = v2::from_storage(permissions);
    promise.resolve(permissions_view);
}

void
PermissionsImpl::contains(
    v2::Promise<bool> promise, const v2::PermissionSet& permissions)
{
    if(!extension_for(promise.extension_id())) {
        promise.reject("No extension with id " + promise.extension_id());
        return;
    }
    promise.resolve(contains_all(active_permissions_for(promise.extension_id()), permissions));
}

void
PermissionsImpl::request(
    v2::Promise<bool> promise, const v2::PermissionSet& permissions)
{
    const std::string ext_id = promise.extension_id();
    auto extension = extension_for(ext_id);
    if(!extension) {
        promise.reject("No extension with id " + ext_id);
        return;
    }

    const v2::PermissionSetStorage active = active_permissions_for(ext_id);
    if(contains_all(active, permissions)) {
        promise.resolve(true);
        return;
    }

    const OptionalGrants declared_optional = declared_optional_for(*extension);
    const auto active_perms_vec = active.permissions.value_or(std::vector<std::string>{});
    const auto active_origins_vec = active.origins.value_or(std::vector<std::string>{});
    const std::set<std::string> active_perms(active_perms_vec.begin(), active_perms_vec.end());
    const std::set<std::string> active_origins(active_origins_vec.begin(), active_origins_vec.end());

    std::vector<std::string> delta_perms;
    std::vector<std::string> delta_origins;

    if(permissions.permissions) {
        for(const auto& raw_perm : *permissions.permissions) {
            if(is_origin_permission(raw_perm)) {
                if(origin_covered_by(active_origins, raw_perm)) {
                    continue;
                }
                if(!origin_covered_by(declared_optional.origins, raw_perm)) {
                    promise.reject(
                        "Optional origin '" + raw_perm
                        + "' is not declared in manifest optional_permissions / optional_host_permissions");
                    return;
                }
                delta_origins.push_back(raw_perm);
            } else {
                if(active_perms.contains(raw_perm)) {
                    continue;
                }
                if(!declared_optional.permissions.contains(raw_perm)) {
                    promise.reject(
                        "Optional permission '" + raw_perm
                        + "' is not declared in manifest optional_permissions");
                    return;
                }
                delta_perms.push_back(raw_perm);
            }
        }
    }

    if(permissions.origins) {
        for(const auto& origin : *permissions.origins) {
            if(origin_covered_by(active_origins, origin)) {
                continue;
            }
            if(!origin_covered_by(declared_optional.origins, origin)) {
                promise.reject(
                    "Optional origin '" + origin
                    + "' is not declared in manifest optional_host_permissions");
                return;
            }
            delta_origins.push_back(origin);
        }
    }

    if(delta_perms.empty() && delta_origins.empty()) {
        promise.resolve(true);
        return;
    }

    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    if(!runtime || !runtime->platform_bridge().request_permissions) {
        // Without a permission prompt UI bridge attached, do not grant new optional privileges.
        promise.resolve(false);
        return;
    }

    const std::string ext_name = extension->default_title().value_or(ext_id);
    auto profile_world = m_profile_world;
    runtime->platform_bridge().request_permissions(
        ext_id,
        ext_name,
        delta_perms,
        delta_origins,
        [profile_world, ext_id, delta_perms, delta_origins, promise](bool granted) mutable {
            if(!granted) {
                promise.resolve(false);
                return;
            }
            auto locked = profile_world.lock();
            auto* rt = locked
                ? static_cast<WebExtensionsRuntimeImpl*>(locked->runtime())
                : nullptr;
            if(!rt) {
                promise.resolve(false);
                return;
            }
            auto* self = static_cast<PermissionsImpl*>(rt);
            auto& grants = self->m_optional_grants[ext_id];
            for(const auto& p : delta_perms) {
                grants.permissions.insert(p);
            }
            for(const auto& o : delta_origins) {
                grants.origins.insert(o);
            }
            self->persist_optional_grants(ext_id);

            v2::PermissionSetStorage added;
            added.permissions = delta_perms;
            added.origins = delta_origins;
            self->onAdded.notify_extension(ext_id, v2::from_storage(added));
            promise.resolve(true);
        });
}

void
PermissionsImpl::remove(
    v2::Promise<bool> promise, const v2::PermissionSet& permissions)
{
    const std::string ext_id = promise.extension_id();
    if(!extension_for(ext_id)) {
        promise.reject("No extension with id " + ext_id);
        return;
    }

    const v2::PermissionSetStorage required = required_permissions_for(ext_id);
    const auto req_perms_vec = required.permissions.value_or(std::vector<std::string>{});
    const auto req_origins_vec = required.origins.value_or(std::vector<std::string>{});
    const std::set<std::string> req_perms(req_perms_vec.begin(), req_perms_vec.end());
    const std::set<std::string> req_origins(req_origins_vec.begin(), req_origins_vec.end());

    // Required manifest permissions cannot be removed.
    if(permissions.permissions) {
        for(const auto& p : *permissions.permissions) {
            if((!is_origin_permission(p) && req_perms.contains(p))
                || (is_origin_permission(p) && req_origins.contains(p))) {
                promise.resolve(false);
                return;
            }
        }
    }
    if(permissions.origins) {
        for(const auto& o : *permissions.origins) {
            if(req_origins.contains(o)) {
                promise.resolve(false);
                return;
            }
        }
    }

    auto grants_it = m_optional_grants.find(ext_id);
    if(grants_it == m_optional_grants.end()) {
        promise.resolve(false);
        return;
    }

    std::vector<std::string> removed_perms;
    std::vector<std::string> removed_origins;

    if(permissions.permissions) {
        for(const auto& p : *permissions.permissions) {
            if(is_origin_permission(p)) {
                if(grants_it->second.origins.erase(p) > 0) {
                    removed_origins.push_back(p);
                }
            } else {
                if(grants_it->second.permissions.erase(p) > 0) {
                    removed_perms.push_back(p);
                }
            }
        }
    }
    if(permissions.origins) {
        for(const auto& o : *permissions.origins) {
            if(grants_it->second.origins.erase(o) > 0) {
                removed_origins.push_back(o);
            }
        }
    }

    if(removed_perms.empty() && removed_origins.empty()) {
        promise.resolve(false);
        return;
    }

    if(grants_it->second.permissions.empty() && grants_it->second.origins.empty()) {
        m_optional_grants.erase(grants_it);
    }
    persist_optional_grants(ext_id);

    v2::PermissionSetStorage removed;
    removed.permissions = removed_perms;
    removed.origins = removed_origins;
    onRemoved.notify_extension(ext_id, v2::from_storage(removed));
    promise.resolve(true);
}

void
PermissionsImpl::addHostAccessRequest(
    v2::Promise<void> promise, const v2::HostAccessRequest&)
{
    promise.reject("permissions.addHostAccessRequest is not implemented");
}

void
PermissionsImpl::removeHostAccessRequest(
    v2::Promise<void> promise, const v2::HostAccessRequest&)
{
    promise.reject("permissions.removeHostAccessRequest is not implemented");
}

std::shared_ptr<WebExtension>
PermissionsImpl::extension_for(const std::string& extension_id) const
{
    auto profile_world = m_profile_world.lock();
    if(!profile_world) return nullptr;
    auto* runtime = profile_world->runtime();
    if(!runtime) return nullptr;
    for(const auto& weak_extension : runtime->get_extensions().value_or(WebExtensionList())) {
        auto extension = weak_extension.lock();
        if(extension && extension->extension_id().value == extension_id) {
            return extension;
        }
    }
    return nullptr;
}

PermissionsImpl::OptionalGrants
PermissionsImpl::declared_optional_for(const WebExtension& extension) const
{
    OptionalGrants out;
    if(auto manifest = parse_permission_manifest(extension)) {
        for(const auto& p : manifest->optional_permissions.value_or(std::vector<std::string>{})) {
            if(is_origin_permission(p)) {
                out.origins.insert(p);
            } else {
                out.permissions.insert(p);
            }
        }
        for(const auto& o : manifest->optional_host_permissions.value_or(std::vector<std::string>{})) {
            out.origins.insert(o);
        }
    }
    return out;
}

v2::PermissionSetStorage
PermissionsImpl::required_permissions_for(const std::string& extension_id) const
{
    std::set<std::string> named_permissions;
    std::set<std::string> origins;
    std::set<std::string> data_collection;
    auto extension = extension_for(extension_id);
    if(!extension) {
        return {};
    }

    auto add_permission = [&](const std::string& permission) {
        if(is_origin_permission(permission)) {
            origins.insert(permission);
        } else {
            named_permissions.insert(permission);
        }
    };

    // WebExtension::permissions() is the effective named permission set. It
    // includes the declared debug permission only when debug mode grants it.
    for(const auto& permission : extension->permissions()) {
        add_permission(permission);
    }

    if(auto manifest = parse_permission_manifest(*extension)) {
        for(const auto& origin : manifest->host_permissions.value_or(std::vector<std::string>())) {
            origins.insert(origin);
        }
        if(manifest->browser_specific_settings
            && manifest->browser_specific_settings->gecko
            && manifest->browser_specific_settings->gecko->data_collection_permissions) {
            const auto& declared =
                manifest->browser_specific_settings->gecko->data_collection_permissions->required;
            const auto declared_values = declared.value_or(std::vector<std::string>());
            data_collection.insert(declared_values.begin(), declared_values.end());
        }
    }

    for(const auto& content_script : extension->content_scripts()) {
        origins.insert(content_script.matches.begin(), content_script.matches.end());
    }

    return {
        .permissions = sorted_values(named_permissions),
        .origins = sorted_values(origins),
        .data_collection = sorted_values(data_collection),
    };
}

v2::PermissionSetStorage
PermissionsImpl::active_permissions_for(const std::string& extension_id) const
{
    v2::PermissionSetStorage result = required_permissions_for(extension_id);
    auto it = m_optional_grants.find(extension_id);
    if(it == m_optional_grants.end()) {
        return result;
    }

    std::set<std::string> named_permissions;
    if(result.permissions) {
        named_permissions.insert(result.permissions->begin(), result.permissions->end());
    }
    named_permissions.insert(it->second.permissions.begin(), it->second.permissions.end());

    std::set<std::string> origins;
    if(result.origins) {
        origins.insert(result.origins->begin(), result.origins->end());
    }
    origins.insert(it->second.origins.begin(), it->second.origins.end());

    result.permissions = sorted_values(named_permissions);
    result.origins = sorted_values(origins);
    return result;
}

bool
PermissionsImpl::origin_covered_by(
    const std::set<std::string>& allowed_origins, const std::string& requested)
{
    if(allowed_origins.contains(requested) || allowed_origins.contains("<all_urls>")) {
        return true;
    }
    if(allowed_origins.contains("*://*/*")
        && (requested.starts_with("http://")
            || requested.starts_with("https://")
            || requested.starts_with("*://"))) {
        return true;
    }
    // Check host-pattern coverage when requested is a concrete URL or narrower pattern.
    const orion::Uri parsed = orion::Uri::parse_strict(requested.c_str());
    const std::string scheme = extra_detail::to_lower_ascii(parsed.scheme());
    if(scheme == "http" || scheme == "https") {
        for(const auto& allowed : allowed_origins) {
            if(extra_detail::url_matches_host_pattern(allowed, parsed)) {
                return true;
            }
        }
    }
    return false;
}

bool
PermissionsImpl::contains_all(
    const v2::PermissionSetStorage& active, const v2::PermissionSet& requested)
{
    const auto active_named = active.permissions.value_or(std::vector<std::string>());
    const auto active_origins = active.origins.value_or(std::vector<std::string>());
    const auto active_data_collection =
        active.data_collection.value_or(std::vector<std::string>());
    const std::set<std::string> named_permissions(active_named.begin(), active_named.end());
    const std::set<std::string> origins(active_origins.begin(), active_origins.end());
    const std::set<std::string> data_collection(
        active_data_collection.begin(), active_data_collection.end());

    const auto all_present = [](const std::vector<std::string>* requested_values,
                                const std::set<std::string>& active_values) {
        return !requested_values || std::all_of(
            requested_values->begin(), requested_values->end(),
            [&](const std::string& value) { return active_values.contains(value); });
    };
    const auto all_origins_present = [&](const std::vector<std::string>* requested_values) {
        if(!requested_values) {
            return true;
        }
        return std::all_of(
            requested_values->begin(), requested_values->end(),
            [&](const std::string& value) {
                return origin_covered_by(origins, value);
            });
    };
    return all_present(requested.permissions, named_permissions)
        && all_origins_present(requested.origins)
        && all_present(requested.data_collection, data_collection);
}

} // namespace WebExtensions
