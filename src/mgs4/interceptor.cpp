#include "mgs4/interceptor.h"

#include <atomic>
#include <cstdint>

#include <safetyhook.hpp>

#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/frametiming.h"

// The Signal Interceptor's list of stations.
//
// The item's update calls this routine once per frame while the item is in use.
// It keeps two counters in the item's work area, both in calls: one counts down
// from 8 before the next character of the newest line is shown, the other
// counts up to 60 before that line joins the list and the older ones move up.
// "Searching..." and the station names all pass through it.
//
// It only writes text that stays on screen until written again, so skipping a
// call leaves the display as it was. The station number it consumes is a global
// the game script sets, and it stays set until the next call that runs picks it
// up, so no station is lost.

namespace
{
    constexpr const char* kTextUpdateSignature =
        "48 89 5C 24 18 48 89 6C 24 20 56 48 83 EC 20 FF 81 9C 00 00 00";

    SafetyHookInline g_textUpdate{};
    const uint32_t* g_frameTickDelta60 = nullptr;

    std::atomic<uint64_t> g_calls{0};
    std::atomic<uint64_t> g_gated{0};

    void __fastcall TextUpdateHook(uint8_t* item)
    {
        g_calls.fetch_add(1, std::memory_order_relaxed);

        if (config::Get().gateSignalInterceptor && *g_frameTickDelta60 == 0)
        {
            g_gated.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        g_textUpdate.unsafe_call(item);
    }
} // namespace

bool mgs4::InstallInterceptorTiming()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid())
    {
        logging::Error("interceptor: the 60 Hz tick source is unavailable");
        return false;
    }

    const module_info::Section& text = module_info::Text();
    const size_t matches = memory::CountMatches(text, kTextUpdateSignature);
    if (matches != 1)
    {
        logging::Error("interceptor: the text update signature matched {} times, expected 1",
                       matches);
        return false;
    }

    uint8_t* update = memory::Scan(text, kTextUpdateSignature);
    logging::Address("interceptorTextUpdate", reinterpret_cast<uintptr_t>(update));

    g_frameTickDelta60 = reinterpret_cast<const uint32_t*>(timing.tickDelta60);
    g_textUpdate = safetyhook::create_inline(update, reinterpret_cast<void*>(&TextUpdateHook));
    if (!g_textUpdate)
    {
        logging::Error("interceptor: failed to hook the text update");
        return false;
    }

    logging::Info("interceptor: station text gated to the native 60 Hz tick");
    return true;
}

void mgs4::LogInterceptorCounters(double intervalSeconds)
{
    static uint64_t lastCalls = 0, lastGated = 0;

    const uint64_t calls = g_calls.load(std::memory_order_relaxed);
    if (calls == lastCalls || intervalSeconds <= 0.0)
        return;

    const uint64_t gated = g_gated.load(std::memory_order_relaxed);
    logging::Info("survey: interceptor text {:.0f}/s (gated {:.0f}/s)",
                  static_cast<double>(calls - lastCalls) / intervalSeconds,
                  static_cast<double>(gated - lastGated) / intervalSeconds);
    lastCalls = calls;
    lastGated = gated;
}
