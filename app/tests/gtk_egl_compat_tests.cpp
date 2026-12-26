#include "util/gtk_egl_compat.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

using namespace cirrus::gtk_egl_compat;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while (0)

constexpr EglInt kEglSurfaceType = 0x3033;
constexpr EglInt kEglWindowBit = 0x0004;
constexpr EglInt kEglRedSize = 0x3024;
constexpr EglInt kEglAlphaSize = 0x3021;

struct FakeEglState {
    bool has_es1 = false;
    bool has_es2 = true;
    bool has_gl = true;
    int calls = 0;
    int thunk_calls = 0;
    int thunk_depth = 0;
    int max_thunk_depth = 0;
    std::vector<EglInt> seen_renderable_types;
    EglChooseConfigFn* slot_to_rewrite = nullptr;
    EglChooseConfigFn resolved_fn = nullptr;
};

FakeEglState g_fake{};

EglBoolean
fake_real_choose_config(
    void* /*display*/,
    const EglInt* attrib_list,
    void** configs,
    EglInt config_size,
    EglInt* num_config)
{
    ++g_fake.calls;
    if (!num_config) {
        return 0;
    }

    // Per EGL 1.5, omitted EGL_RENDERABLE_TYPE defaults to EGL_OPENGL_ES_BIT (0x1).
    EglInt renderable = 0x0001;
    if (attrib_list) {
        for (int i = 0; attrib_list[i] != kEglNone; i += 2) {
            if (attrib_list[i] == kEglRenderableType) {
                renderable = attrib_list[i + 1];
            }
        }
    }
    g_fake.seen_renderable_types.push_back(renderable);

    const bool matched =
        ((renderable & 0x0001) && g_fake.has_es1) ||
        ((renderable & kEglOpenglEs2Bit) && g_fake.has_es2) ||
        ((renderable & kEglOpenglBit) && g_fake.has_gl);

    if (!matched) {
        *num_config = 0;
        return 1;
    }

    *num_config = 2;
    if (configs && config_size >= 2) {
        configs[0] = reinterpret_cast<void*>(0x101);
        configs[1] = reinterpret_cast<void*>(0x102);
    }
    return 1;
}

EglBoolean
fake_epoxy_lazy_resolver(
    void* display,
    const EglInt* attrib_list,
    void** configs,
    EglInt config_size,
    EglInt* num_config)
{
    if (g_fake.slot_to_rewrite && g_fake.resolved_fn) {
        *g_fake.slot_to_rewrite = g_fake.resolved_fn;
    }
    return fake_real_choose_config(display, attrib_list, configs, config_size, num_config);
}

// Mirrors real libepoxy's epoxy_eglChooseConfig_global_rewrite_ptr:
// only rewrites the slot when it still points to this thunk, then tail-calls *slot.
// If the compat wrapper leaves *slot pointing to itself, this recurses infinitely.
EglBoolean
fake_epoxy_global_rewrite_ptr(
    void* display,
    const EglInt* attrib_list,
    void** configs,
    EglInt config_size,
    EglInt* num_config)
{
    ++g_fake.thunk_calls;
    ++g_fake.thunk_depth;
    if (g_fake.thunk_depth > g_fake.max_thunk_depth) {
        g_fake.max_thunk_depth = g_fake.thunk_depth;
    }
    CHECK(g_fake.thunk_depth <= 2); // catch self-recursion immediately without stack overflow

    if (g_fake.slot_to_rewrite && g_fake.resolved_fn &&
        *g_fake.slot_to_rewrite == &fake_epoxy_global_rewrite_ptr) {
        *g_fake.slot_to_rewrite = g_fake.resolved_fn;
    }

    EglChooseConfigFn target =
        g_fake.slot_to_rewrite ? *g_fake.slot_to_rewrite : g_fake.resolved_fn;
    EglBoolean ok = target(display, attrib_list, configs, config_size, num_config);
    --g_fake.thunk_depth;
    return ok;
}

void
test_version_gate()
{
    CHECK(should_install_for_gtk_version(4, 22));
    CHECK(should_install_for_gtk_version(4, 18));
    CHECK(should_install_for_gtk_version(4, 23));
    CHECK(!should_install_for_gtk_version(4, 24));
    CHECK(!should_install_for_gtk_version(4, 26));
    CHECK(!should_install_for_gtk_version(3, 24));
    CHECK(!should_install_for_gtk_version(5, 0));
}

void
test_attrib_helpers()
{
    const EglInt without_rt[] = {
        kEglSurfaceType, kEglWindowBit,
        kEglRedSize, 8,
        kEglAlphaSize, 8,
        kEglNone,
    };
    CHECK(!attrib_list_has_renderable_type(without_rt));

    EglInt out[16] = {};
    CHECK(append_renderable_type(without_rt, out, 16, kEglOpenglEs2Bit));
    CHECK(attrib_list_has_renderable_type(out));
    CHECK(out[6] == kEglRenderableType);
    CHECK(out[7] == kEglOpenglEs2Bit);
    CHECK(out[8] == kEglNone);

    // Overflow guard
    EglInt tiny[8] = {};
    CHECK(!append_renderable_type(without_rt, tiny, 8, kEglOpenglEs2Bit));
}

void
test_lazy_epoxy_slot_and_es2_fallback()
{
    g_fake = FakeEglState{};
    g_fake.has_es1 = false;
    g_fake.has_es2 = true;
    g_fake.has_gl = true;

    EglChooseConfigFn slot = &fake_epoxy_lazy_resolver;
    g_fake.slot_to_rewrite = &slot;
    g_fake.resolved_fn = &fake_real_choose_config;

    CHECK(install_on_slot(&slot));
    CHECK(slot != &fake_epoxy_lazy_resolver);

    const EglInt gtk422_attrs[] = {
        kEglSurfaceType, kEglWindowBit,
        kEglRedSize, 8,
        kEglAlphaSize, 8,
        kEglNone,
    };

    // Call 1 (count query, triggers lazy resolver rewrite): should capture resolved fn
    // and retry with EGL_OPENGL_ES2_BIT.
    EglInt count = -1;
    CHECK(slot(nullptr, gtk422_attrs, nullptr, -1, &count) == 1);
    CHECK(count == 2);
    CHECK(slot != &fake_real_choose_config); // wrapper stayed installed after lazy rewrite
    CHECK(g_fake.seen_renderable_types.size() == 2);
    CHECK(g_fake.seen_renderable_types[0] == 0x0001);
    CHECK(g_fake.seen_renderable_types[1] == kEglOpenglEs2Bit);

    // Call 2 (config fetch): wrapper still intercepts and returns matching configs.
    void* cfgs[2] = {};
    EglInt fetched = 0;
    CHECK(slot(nullptr, gtk422_attrs, cfgs, 2, &fetched) == 1);
    CHECK(fetched == 2);
    CHECK(cfgs[0] == reinterpret_cast<void*>(0x101));
    CHECK(cfgs[1] == reinterpret_cast<void*>(0x102));

    // If caller already specified EGL_RENDERABLE_TYPE=ES1, do NOT override caller intent.
    g_fake.seen_renderable_types.clear();
    const EglInt explicit_es1[] = {
        kEglRenderableType, 0x0001,
        kEglNone,
    };
    count = -1;
    CHECK(slot(nullptr, explicit_es1, nullptr, -1, &count) == 1);
    CHECK(count == 0);
    CHECK(g_fake.seen_renderable_types.size() == 1);

    // If ES2 is also unavailable, fall back to EGL_OPENGL_BIT.
    g_fake.has_es2 = false;
    g_fake.has_gl = true;
    g_fake.seen_renderable_types.clear();
    count = -1;
    CHECK(slot(nullptr, gtk422_attrs, nullptr, -1, &count) == 1);
    CHECK(count == 2);
    CHECK(g_fake.seen_renderable_types.size() == 3);
    CHECK(g_fake.seen_renderable_types[0] == 0x0001);
    CHECK(g_fake.seen_renderable_types[1] == kEglOpenglEs2Bit);
    CHECK(g_fake.seen_renderable_types[2] == kEglOpenglBit);

    uninstall_for_tests();
    CHECK(slot == &fake_real_choose_config);
}

void
test_epoxy_global_rewrite_ptr_tail_call_no_recursion()
{
    // Case 1: first call triggers ES2 fallback on real libepoxy-style tail-calling thunk.
    g_fake = FakeEglState{};
    g_fake.has_es1 = false;
    g_fake.has_es2 = true;
    g_fake.has_gl = true;

    EglChooseConfigFn slot = &fake_epoxy_global_rewrite_ptr;
    g_fake.slot_to_rewrite = &slot;
    g_fake.resolved_fn = &fake_real_choose_config;

    CHECK(install_on_slot(&slot));
    const EglChooseConfigFn wrapper = slot;
    CHECK(wrapper != &fake_epoxy_global_rewrite_ptr);

    const EglInt gtk422_attrs[] = {
        kEglSurfaceType, kEglWindowBit,
        kEglRedSize, 8,
        kEglAlphaSize, 8,
        kEglNone,
    };

    EglInt count = -1;
    CHECK(slot(nullptr, gtk422_attrs, nullptr, -1, &count) == 1);
    CHECK(count == 2);
    CHECK(slot == wrapper);
    CHECK(g_fake.thunk_calls == 1);
    CHECK(g_fake.max_thunk_depth == 1);
    CHECK(g_fake.seen_renderable_types.size() == 2);
    CHECK(g_fake.seen_renderable_types[0] == 0x0001);
    CHECK(g_fake.seen_renderable_types[1] == kEglOpenglEs2Bit);

    // Subsequent calls must bypass the lazy thunk completely and keep the wrapper installed.
    void* cfgs[2] = {};
    EglInt fetched = 0;
    CHECK(slot(nullptr, gtk422_attrs, cfgs, 2, &fetched) == 1);
    CHECK(fetched == 2);
    CHECK(slot == wrapper);
    CHECK(g_fake.thunk_calls == 1);

    uninstall_for_tests();
    CHECK(slot == &fake_real_choose_config);

    // Case 2: direct first-call success (ES1 present) also resolves cleanly without recursion.
    g_fake = FakeEglState{};
    g_fake.has_es1 = true;
    g_fake.has_es2 = true;
    g_fake.has_gl = true;

    slot = &fake_epoxy_global_rewrite_ptr;
    g_fake.slot_to_rewrite = &slot;
    g_fake.resolved_fn = &fake_real_choose_config;

    CHECK(install_on_slot(&slot));
    CHECK(slot != &fake_epoxy_global_rewrite_ptr);
    count = -1;
    CHECK(slot(nullptr, gtk422_attrs, nullptr, -1, &count) == 1);
    CHECK(count == 2);
    CHECK(g_fake.thunk_calls == 1);
    CHECK(g_fake.max_thunk_depth == 1);
    CHECK(g_fake.seen_renderable_types.size() == 1);
    CHECK(g_fake.seen_renderable_types[0] == 0x0001);

    // Second call still bypasses thunk.
    count = -1;
    CHECK(slot(nullptr, gtk422_attrs, nullptr, -1, &count) == 1);
    CHECK(count == 2);
    CHECK(g_fake.thunk_calls == 1);

    uninstall_for_tests();
    CHECK(slot == &fake_real_choose_config);
}

} // namespace

int
main()
{
    test_version_gate();
    test_attrib_helpers();
    test_lazy_epoxy_slot_and_es2_fallback();
    test_epoxy_global_rewrite_ptr_tail_call_no_recursion();
    std::printf("gtk_egl_compat_tests: PASS\n");
    return 0;
}
