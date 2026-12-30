#include "mgs4/wind.h"

#include <atomic>
#include <cstdint>

#include <safetyhook.hpp>

#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/frametiming.h"

// Global wind.
//
// The wind update owns its own timeline: it advances a global wind state that
// everything light enough reads as a force. Nothing else moves its inputs, so
// unlike a cloth solver hanging off animated bones it is not being paced by
// something else that has to be matched. That makes it the same shape of
// problem as cutscene playback, and it takes the same treatment: run it on
// native 60 Hz ticks and let the frame rate be whatever it is.
//
// This is why gating is right here and was wrong for cloth. Gating suits a
// system that owns its timeline end to end. Cloth is one stage of a chain
// whose earlier stage is animation, so gating it left it stepping against
// anchors that had already moved.
//
// The visible symptom was three unrelated-looking faults with one cause:
// Snake's bandana lifting off his head, Vamp's dogtags flailing, and Naomi's
// hair flying about, all in the same high-wind scene, and all settling the
// instant the frame rate dropped to 60 with nothing else changed. Everything
// affected is light; the weighted coats in the same scene were unaffected
// throughout.
//
// Worth recording why this took a while to find: the hair solver's own timing
// was measured to be identical at 60 and at 240, same call rate, same step,
// same substep count. That ruled out its clock and pointed at its inputs,
// which is what led here.

namespace
{
    constexpr const char* kWindManagerUpdateSignature =
        "40 53 48 81 EC 80 00 00 00 48 8B D9 E8 ?? ?? ?? ?? 8B";

    SafetyHookInline g_windManagerUpdate{};
    const uint32_t* g_frameTickDelta60 = nullptr;

    std::atomic<uint64_t> g_calls{0};
    std::atomic<uint64_t> g_gated{0};

    bool IsNativeTick()
    {
        return g_frameTickDelta60 == nullptr || *g_frameTickDelta60 != 0;
    }

    void __fastcall WindManagerUpdateHook(uint8_t* windManager)
    {
        g_calls.fetch_add(1, std::memory_order_relaxed);

        if (config::Get().freezeSolver == config::Settings::Solver::Wind)
            return;

        if (config::Get().gateWind && !IsNativeTick())
        {
            g_gated.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        g_windManagerUpdate.unsafe_call(windManager);
    }
} // namespace

bool mgs4::InstallWindTimingFix()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid())
    {
        logging::Error("wind: the 60 Hz tick source is unavailable");
        return false;
    }

    g_frameTickDelta60 = reinterpret_cast<const uint32_t*>(timing.tickDelta60);

    const module_info::Section& text = module_info::Text();
    const size_t matches = memory::CountMatches(text, kWindManagerUpdateSignature);
    if (matches != 1)
    {
        logging::Error("wind: the wind update signature matched {} times, expected 1", matches);
        g_frameTickDelta60 = nullptr;
        return false;
    }

    uint8_t* update = memory::Scan(text, kWindManagerUpdateSignature);
    logging::Address("windManagerUpdate", reinterpret_cast<uintptr_t>(update));

    g_windManagerUpdate =
        safetyhook::create_inline(update, reinterpret_cast<void*>(&WindManagerUpdateHook));
    if (!g_windManagerUpdate)
    {
        logging::Error("wind: failed to hook the wind update");
        g_frameTickDelta60 = nullptr;
        return false;
    }

    logging::Info("wind: gated to the native 60 Hz tick");
    return true;
}

void mgs4::LogWindCounters(double intervalSeconds)
{
    static uint64_t lastCalls = 0, lastGated = 0;

    const uint64_t calls = g_calls.load(std::memory_order_relaxed);
    if (calls == 0)
        return;

    const uint64_t gated = g_gated.load(std::memory_order_relaxed);
    const auto rate = [intervalSeconds](uint64_t now, uint64_t& last) {
        const double per =
            intervalSeconds > 0.0 ? static_cast<double>(now - last) / intervalSeconds : 0.0;
        last = now;
        return per;
    };

    logging::Info("survey: wind {:.0f}/s (gated {:.0f}/s)", rate(calls, lastCalls),
                  rate(gated, lastGated));
}
