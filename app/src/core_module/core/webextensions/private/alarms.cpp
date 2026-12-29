#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include <common/src/dispatch.h>
#include <core/webextensions/private/alarms.h>
#include <core/webextensions/runtime_impl.h>
#include <rfl/json.hpp>

namespace WebExtensions {

namespace {
// Enforce Chrome MV3-compatible minimum repeating period (30 s = 0.5 min) and a
// 1000 ms hard floor on alarm scheduling so extensions cannot spin 0 ms timers.
constexpr double kMinRepeatingPeriodMinutes = 0.5;
constexpr double kMinAlarmDelayMs = 1000.0;
constexpr double kMaxAlarmDelayMs = 1e15;

constexpr const char* kAlarmsStorageId = "__internal_alarms";
constexpr const char* kAlarmsStorageKey = "alarms";

struct PersistedAlarm {
    std::string name;
    double scheduledTime = 0.0;
    std::optional<double> periodInMinutes;
    bool persistAcrossSessions = true;
};

double
clamp_repeating_period_minutes(double period_minutes)
{
    if (!std::isfinite(period_minutes)) {
        return kMinRepeatingPeriodMinutes;
    }
    return std::max(period_minutes, kMinRepeatingPeriodMinutes);
}
} // namespace

void
AlarmsImpl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

async_task<void>
AlarmsImpl::load_extension(const std::string& extension_id)
{
    auto profile_world = m_profile_world;
    auto world = profile_world.lock();
    if(!world) co_return;

    orion::ExtensionStorageAreas::GetQuery query;
    query.extension_id = orion::ExtensionId(extension_id);
    query.storage_id = kAlarmsStorageId;
    query.key_values.push_back({.key = kAlarmsStorageKey, .value = std::nullopt});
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

    auto* self = static_cast<AlarmsImpl*>(runtime);
    bool restored_any = false;
    self->updateNowTime();
    const double now_ms = static_cast<double>(self->m_now.count());

    for(const auto& kv : reply.key_values) {
        if(kv.key != kAlarmsStorageKey || !kv.value || kv.value->empty()) {
            continue;
        }
        auto parsed = rfl::json::read<std::vector<PersistedAlarm>>(*kv.value);
        if(!parsed) {
            continue;
        }
        auto& ext_alarms = self->m_extensions_alarms_map[extension_id].alarms;
        for(const auto& item : *parsed) {
            if(!item.persistAcrossSessions || !std::isfinite(item.scheduledTime)) {
                continue;
            }
            // Don't clobber an alarm already created during startup before load completed.
            if(ext_alarms.contains(item.name)) {
                continue;
            }
            auto alarm = std::make_shared<AlarmImpl>();
            alarm->extension_id = extension_id;
            alarm->name = item.name;
            alarm->scheduledTime = std::max(item.scheduledTime, now_ms + kMinAlarmDelayMs);
            if(item.periodInMinutes) {
                alarm->periodInMinutes = clamp_repeating_period_minutes(*item.periodInMinutes);
            }
            alarm->persistAcrossSessions = true;
            alarm->valid = true;
            ext_alarms[item.name] = std::move(alarm);
            restored_any = true;
        }
    }

    if(restored_any) {
        self->scheduleTimer();
    }
    co_return;
}

void
AlarmsImpl::clear_extension(const std::string& extension_id)
{
    auto it = m_extensions_alarms_map.find(extension_id);
    if(it == m_extensions_alarms_map.end()) {
        return;
    }
    for(auto& [name, alarm] : it->second.alarms) {
        alarm->valid = false;
    }
    m_extensions_alarms_map.erase(it);
}

void
AlarmsImpl::clear_all()
{
    for(auto& [ext_id, ext_alarms] : m_extensions_alarms_map) {
        for(auto& [name, alarm] : ext_alarms.alarms) {
            alarm->valid = false;
        }
    }
    m_extensions_alarms_map.clear();
}

void
AlarmsImpl::persistExtensionAlarms(const std::string& extension_id)
{
    auto world = m_profile_world.lock();
    if(!world) {
        return;
    }

    std::vector<PersistedAlarm> payload;
    if(auto it = m_extensions_alarms_map.find(extension_id); it != m_extensions_alarms_map.end()) {
        for(const auto& [name, alarm] : it->second.alarms) {
            if(!alarm || !alarm->valid) {
                continue;
            }
            const bool persist = alarm->persistAcrossSessions;
            if(!persist) {
                continue;
            }
            PersistedAlarm item;
            item.name = alarm->name;
            item.scheduledTime = alarm->scheduledTime;
            item.periodInMinutes = alarm->periodInMinutes;
            item.persistAcrossSessions = true;
            payload.push_back(std::move(item));
        }
    }

    if(payload.empty()) {
        orion::ExtensionStorageAreas::ClearQuery clear_query;
        clear_query.extension_id = orion::ExtensionId(extension_id);
        clear_query.storage_id = kAlarmsStorageId;
        world->core_api().extension_storage_areas_clear(
            std::move(clear_query),
            [](orion::ExtensionStorageAreas::MutationReply) {});
        return;
    }

    orion::ExtensionStorageAreas::SetQuery set_query;
    set_query.extension_id = orion::ExtensionId(extension_id);
    set_query.storage_id = kAlarmsStorageId;
    set_query.key_values.push_back({
        .key = kAlarmsStorageKey,
        .value = rfl::json::write(payload),
    });
    world->core_api().extension_storage_areas_set(
        std::move(set_query),
        [](orion::ExtensionStorageAreas::MutationReply) {});
}

void
AlarmsImpl::clear(v2::Promise<bool> promise, const std::string* name)
{
    const std::string& extension_id = promise.extension_id();
    auto ext_it = m_extensions_alarms_map.find(extension_id);
    if(ext_it == m_extensions_alarms_map.end()) {
        promise.resolve(false);
        return;
    }
    auto it = ext_it->second.alarms.find(name ? *name : "");
    if(it == ext_it->second.alarms.end()) {
        promise.resolve(false);
        return;
    }
    it->second->valid = false;
    ext_it->second.alarms.erase(it);
    if(ext_it->second.alarms.empty()) {
        m_extensions_alarms_map.erase(ext_it);
    }
    persistExtensionAlarms(extension_id);
    promise.resolve(true);
}

void
AlarmsImpl::clearAll(v2::Promise<bool> promise)
{
    const std::string& extension_id = promise.extension_id();
    auto it = m_extensions_alarms_map.find(extension_id);
    if(it == m_extensions_alarms_map.end() || it->second.alarms.empty()) {
        promise.resolve(false);
        return;
    }
    for(auto& [name, alarm] : it->second.alarms) {
        alarm->valid = false;
    }
    m_extensions_alarms_map.erase(it);
    persistExtensionAlarms(extension_id);
    promise.resolve(true);
}

void
AlarmsImpl::create(
    v2::Promise<void> promise, const std::string* name, const v2::AlarmCreateInfo& alarm_info)
{
    if(alarm_info.when && alarm_info.delayInMinutes) {
        promise.reject("AlarmCreateInfo cannot contain both when and delayInMinutes");
        return;
    }

    updateNowTime();
    const double now_ms = static_cast<double>(m_now.count());
    const std::optional<double> clamped_period = alarm_info.periodInMinutes
        ? std::optional<double>(clamp_repeating_period_minutes(*alarm_info.periodInMinutes))
        : std::nullopt;

    double scheduled_time = 0;
    if(alarm_info.when) {
        const double when_ms = std::isfinite(*alarm_info.when) ? *alarm_info.when : now_ms;
        scheduled_time = std::max(when_ms, now_ms + kMinAlarmDelayMs);
    }
    else if(alarm_info.delayInMinutes) {
        const double delay_ms = std::isfinite(*alarm_info.delayInMinutes)
            ? (*alarm_info.delayInMinutes * 60.0 * 1000.0)
            : 0.0;
        scheduled_time = now_ms + std::max(delay_ms, kMinAlarmDelayMs);
    }
    else if(clamped_period) {
        scheduled_time = now_ms + std::max(*clamped_period * 60.0 * 1000.0, kMinAlarmDelayMs);
    }
    else {
        promise.reject("AlarmCreateInfo requires when, delayInMinutes, or periodInMinutes");
        return;
    }

    const std::string& extension_id = promise.extension_id();
    ExtensionAlarms& extension_alarms = m_extensions_alarms_map[extension_id];
    const std::string alarm_name = name ? *name : "";
    if(auto existing = extension_alarms.alarms.find(alarm_name); existing != extension_alarms.alarms.end()) {
        existing->second->valid = false;
    }
    auto& alarm = *(extension_alarms.alarms[alarm_name] = std::make_shared<AlarmImpl>());
    alarm.extension_id = extension_id;
    alarm.name = alarm_name;
    alarm.scheduledTime = scheduled_time;
    if(clamped_period) {
        alarm.periodInMinutes = *clamped_period;
    }
    alarm.persistAcrossSessions = alarm_info.persistAcrossSessions
        ? *alarm_info.persistAcrossSessions
        : true;
    alarm.valid = true;
    persistExtensionAlarms(extension_id);
    scheduleTimer();
    promise.resolve();
}

void
AlarmsImpl::get(v2::Promise<v2::Alarm> promise, const std::string* name)
{
    const std::string& extension_id = promise.extension_id();
    auto ext_it = m_extensions_alarms_map.find(extension_id);
    if(ext_it == m_extensions_alarms_map.end()) {
        promise.resolve();
        return;
    }
    auto it = ext_it->second.alarms.find(name ? *name : "");
    if(it == ext_it->second.alarms.end()) {
        promise.resolve();
        return;
    }
    const v2::Alarm alarm = v2::from_storage(*it->second);
    promise.resolve(alarm);
}

void
AlarmsImpl::getAll(v2::Promise<std::vector<v2::Alarm>> promise)
{
    const std::string& extension_id = promise.extension_id();
    std::vector<v2::Alarm> alarms;
    auto ext_it = m_extensions_alarms_map.find(extension_id);
    if(ext_it != m_extensions_alarms_map.end()) {
        for(const auto& [name, alarm] : ext_it->second.alarms) {
            alarms.push_back(v2::from_storage(*alarm));
        }
    }
    promise.resolve(alarms);
}

void
AlarmsImpl::triggerAlarm(const std::shared_ptr<AlarmImpl>& alarm)
{
    // alarm is null when the weak_ptr timer hint outlived the alarm
    // (cleared/erased before the timer fired).
    if(!alarm) {
        return;
    }
    if(alarm->valid && alarm->scheduled) {
        const v2::Alarm alarm_view = v2::from_storage(*alarm);
        onAlarm.notify_extension(alarm->extension_id, alarm_view);
        if(alarm->periodInMinutes) {
            const double period_min = clamp_repeating_period_minutes(*alarm->periodInMinutes);
            alarm->periodInMinutes = period_min;
            alarm->scheduledTime = static_cast<double>(m_now.count()) +
                std::max(period_min * 60.0 * 1000.0, kMinAlarmDelayMs);
        }
        else {
            alarm->valid = false;
        }
    }
    alarm->scheduled = false;
}

void
AlarmsImpl::pruneAlarms()
{
    ExtensionsAlarmMap extensions_alarms_map;
    for(auto& [extension_id, extension_alarms] : m_extensions_alarms_map) {
        Alarms alarms;
        for(const auto& [name, alarm] : extension_alarms.alarms) {
            if(!alarm->valid) {
                continue;
            }
            alarms[name] = alarm;
        }
        if(!alarms.empty()) {
            extensions_alarms_map[extension_id].alarms = alarms;
        }
    }
    m_extensions_alarms_map = extensions_alarms_map;
}

void
AlarmsImpl::scheduleTimer()
{
    std::shared_ptr<AlarmImpl> earliestAlarm;
    for(const auto& [extension_id, extension_alarms] : m_extensions_alarms_map) {
        for(const auto& [name, alarm] : extension_alarms.alarms) {
            if(!alarm->valid) {
                continue;
            }
            if(!earliestAlarm || alarm->scheduledTime < earliestAlarm->scheduledTime) {
                earliestAlarm = alarm;
            }
        }
    }
    if(!earliestAlarm || earliestAlarm->scheduled) {
        return;
    }
    double waitFor = earliestAlarm->scheduledTime - static_cast<double>(m_now.count());
    waitFor = std::clamp(
        std::isfinite(waitFor) ? waitFor : kMinAlarmDelayMs,
        kMinAlarmDelayMs,
        kMaxAlarmDelayMs);
    earliestAlarm->scheduled = true;
    std::weak_ptr<AlarmImpl> hint = earliestAlarm;
    auto profile_world = m_profile_world;
    dispatch(orion::on_main_thread(), orion::after(std::chrono::milliseconds((int64_t)waitFor)), [profile_world, hint]() {
        auto world = profile_world.lock();
        std::shared_ptr<AlarmImpl> alarm = hint.lock();
        if(!alarm) return;
        auto* runtime = world
            ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime())
            : nullptr;
        if(!runtime) return;
        auto* alarms = static_cast<AlarmsImpl*>(runtime);
        const std::string ext_id = alarm->extension_id;
        alarms->updateNowTime();
        alarms->triggerAlarm(alarm);
        alarms->pruneAlarms();
        alarms->persistExtensionAlarms(ext_id);
        alarms->scheduleTimer();
    });
}

void
AlarmsImpl::updateNowTime()
{
    m_now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
}

} // namespace WebExtensions
