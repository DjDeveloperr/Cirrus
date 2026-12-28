#include <core/profiles_db/favicon_cleanup_service.h>
#include <core/db/db_tx.h>
#include <common/src/dispatch.h>
#include <common/src/defer.h>

namespace orion {

static constexpr int64_t INITIAL_DELAY_SECS = 60; // 60 seconds (staggered past startup)
static constexpr int64_t PERIOD_SECS = 12 * 3600; // 12 hours (30-day TTL does not need 10-min pruning)
static constexpr int64_t NOT_USED_EXPIRATION_SECS = 60 * 60 * 24 * 30; // 30 days

static Error
prune_favicons(Db* db)
{
    int64_t threshold = static_cast<int64_t>(std::time(nullptr)) - NOT_USED_EXPIRATION_SECS;

    DbTx tx;
    VERIFY(db->try_begin(&tx));

    // favicon_page_urls has ON DELETE CASCADE with PRAGMA foreign_keys = ON.
    VERIFY(db->exec(R"(
        DELETE FROM favicon_icons WHERE stamp <= ?1;
    )", {threshold}));

    if (tx.is_active()) {
        VERIFY(tx.commit());
    }

    SUCCEED();
}

std::shared_ptr<FaviconCleanupService>
FaviconCleanupService::create(std::shared_ptr<Db> db)
{
    return std::shared_ptr<FaviconCleanupService>(new FaviconCleanupService(db));
}

FaviconCleanupService::FaviconCleanupService(std::shared_ptr<Db> db)
    : m_db(db)
    , m_scheduled_counter{0}
    , m_delay{INITIAL_DELAY_SECS}
{
}

void
FaviconCleanupService::start()
{
    schedule_next();
}

void
FaviconCleanupService::schedule_next()
{
    defer([this]{ m_scheduled_counter.fetch_sub(1); });
    if (m_scheduled_counter.fetch_add(1) > 0) {
        return;
    }

    dispatch(orion::on_disk_thread(), orion::after(std::chrono::milliseconds(static_cast<int64_t>(m_delay) * 1000)),
        [guard=shared_from_this()]() {
            prune_favicons(guard->m_db.get());
            guard->m_scheduled_counter.fetch_sub(1);
            guard->schedule_next();
        });
    m_delay = PERIOD_SECS;
    m_scheduled_counter.fetch_add(1);
}

} // namespace orion
