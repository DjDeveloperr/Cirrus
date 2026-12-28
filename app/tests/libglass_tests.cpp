#include "window/main_window/libglass.h"
#include "core_module/core/default_favorites.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

void
test_multi_window_slot_isolation()
{
    LibGlassShm shm{};
    shm.magic = LIBGLASS_MAGIC;
    shm.version = LIBGLASS_VERSION;
    shm.plugin_alive = 1u;
    shm.region_count = LIBGLASS_MAX_REGIONS;

    LibGlassClient client{-1, &shm};

    const int slot1 = libglass_alloc_slot(&client, 1u);
    CHECK(slot1 >= 0);

    LibGlassRegion r1 = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, false);
    r1.surface_id = 1u;
    r1.win_w = 1440.0f;
    r1.win_h = 900.0f;
    r1.w = 260.0f;
    r1.h = 900.0f;
    CHECK(libglass_update_slot(&client, slot1, &r1));

    // Re-requesting the same surface_id reuses its own slot.
    CHECK(libglass_alloc_slot(&client, 1u) == slot1);

    // Opening a second window in the same process MUST allocate a distinct slot
    // instead of stealing slot1 and zeroing window 1's flags.
    const int slot2 = libglass_alloc_slot(&client, 2u);
    CHECK(slot2 >= 0);
    CHECK(slot2 != slot1);
    CHECK(shm.regions[slot1].surface_id == 1u);
    CHECK((shm.regions[slot1].flags & LIBGLASS_FLAG_ACTIVE) != 0u);
    CHECK(shm.regions[slot1].w > 200.0f);

    LibGlassRegion r2 = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, true);
    r2.surface_id = 2u;
    r2.win_w = 1280.0f;
    r2.win_h = 800.0f;
    r2.w = 240.0f;
    r2.h = 800.0f;
    CHECK(libglass_update_slot(&client, slot2, &r2));

    // Closing window 1 clears ONLY slot1 and leaves window 2's glass intact.
    libglass_clear_slot(&client, slot1);
    CHECK(shm.regions[slot1].pid == 0);
    CHECK(shm.regions[slot1].flags == 0u);
    CHECK(shm.regions[slot2].pid == static_cast<int32_t>(getpid()));
    CHECK(shm.regions[slot2].surface_id == 2u);
    CHECK((shm.regions[slot2].flags & LIBGLASS_FLAG_ACTIVE) != 0u);
    CHECK(shm.regions[slot2].w > 200.0f);

    // Reopening a third window can cleanly reclaim the cleared slot1 without touching slot2.
    const int slot3 = libglass_alloc_slot(&client, 3u);
    CHECK(slot3 >= 0);
    CHECK(slot3 != slot2);
    CHECK(shm.regions[slot2].surface_id == 2u);
    CHECK((shm.regions[slot2].flags & LIBGLASS_FLAG_ACTIVE) != 0u);
}

void
test_open_requires_hyprland_signature()
{
    const char* prev = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
    std::string saved = prev ? prev : "";
    const bool had_prev = (prev != nullptr);

    unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    LibGlassClient client{-1, nullptr};
    CHECK(!libglass_open(&client));
    CHECK(client.fd == -1);
    CHECK(client.shm == nullptr);

    setenv("HYPRLAND_INSTANCE_SIGNATURE", "", 1);
    CHECK(!libglass_open(&client));
    CHECK(client.fd == -1);
    CHECK(client.shm == nullptr);

    if (had_prev) {
        setenv("HYPRLAND_INSTANCE_SIGNATURE", saved.c_str(), 1);
    } else {
        unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    }
}

void
test_default_favorites_branding()
{
    bool found_cirrus = false;
    for (const auto& fav : orion::default_favorites) {
        std::string_view title(fav.title);
        std::string_view url(fav.url);
        CHECK(title.find("Orion") == std::string_view::npos);
        CHECK(url.find("orion-linux") == std::string_view::npos);
        if (title == "Cirrus" && url == "https://github.com/DjDeveloperr/Cirrus") {
            found_cirrus = true;
        }
    }
    CHECK(found_cirrus);
}

} // namespace

int
main()
{
    test_multi_window_slot_isolation();
    test_open_requires_hyprland_signature();
    test_default_favorites_branding();

    if (g_failures > 0) {
        std::fprintf(stderr, "cirrus_libglass_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("cirrus_libglass_tests: all passed\n");
    return 0;
}
