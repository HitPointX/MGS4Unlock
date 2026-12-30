#include "mgs4/mash.h"

#include <atomic>
#include <cstdint>

#include <safetyhook.hpp>

#include "core/codescan.h"
#include "core/config.h"
#include "core/log.h"
#include "mgs4/frametiming.h"

// The routine dispatches on an input mode at the top:
//
//     mov  ecx, [rcx + mode]
//     ...
//     test ecx, ecx        ; 0: follow the stick directly
//     je   direct
//     cmp  ecx, 1          ; 1: mash, from the press history
//     jne  done            ; anything else: keep the last result
//
// Everything after `done` (applying the result, running the current state's
// callbacks) is per-frame work that is correct at any rate and has to keep
// running. So rather than skipping the call on frames between 60 Hz ticks,
// the hook sits on the test and, on those frames only, turns mode 1 into a
// value that takes the third branch. The press history then advances exactly
// as often as it does at 60 fps, and nothing else in the routine changes.

namespace
{
    constexpr const char* kMashUpdateSignature =
        "48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 40 48 8B 69";

    constexpr const char* kModeLoadPattern = "8B 89 E4 01 00 00";
    constexpr const char* kModeTestPattern = "85 C9 0F 84 ?? ?? ?? ?? 83 F9 01 0F 85";
    constexpr size_t kPrologueWindow = 0x60;

    constexpr uint32_t kMashMode = 1;
    constexpr uint32_t kHoldMode = 2;

    const int32_t* g_frameTickDelta60 = nullptr;
    SafetyHookMid g_modeHook{};

    std::atomic<uint64_t> g_mashFrames{0};
    std::atomic<uint64_t> g_heldFrames{0};

    void ModeTestHook(safetyhook::Context& ctx)
    {
        if (static_cast<uint32_t>(ctx.rcx) != kMashMode)
            return;

        g_mashFrames.fetch_add(1, std::memory_order_relaxed);
        if (!config::Get().gateMashInput || *g_frameTickDelta60 != 0)
            return;

        g_heldFrames.fetch_add(1, std::memory_order_relaxed);
        ctx.rcx = kHoldMode;
    }
} // namespace

bool mgs4::InstallMashTiming()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid())
    {
        logging::Error("mash: the frame timing struct is unavailable");
        return false;
    }

    uint8_t* update = codescan::FindUnique("mash", "mashInputUpdate", kMashUpdateSignature);
    if (!update)
        return false;

    // The mode has to be loaded into ecx before the test the hook goes on.
    uint8_t* load = codescan::FindOnceIn(update, kPrologueWindow, kModeLoadPattern);
    uint8_t* test = codescan::FindOnceIn(update, kPrologueWindow, kModeTestPattern);
    if (!load || !test || test < load)
    {
        logging::Error("mash: the input mode dispatch does not have the expected shape");
        return false;
    }

    g_frameTickDelta60 = timing.tickDelta60;
    g_modeHook = safetyhook::create_mid(test, &ModeTestHook);
    if (!g_modeHook)
    {
        logging::Error("mash: failed to hook the input mode dispatch");
        g_frameTickDelta60 = nullptr;
        return false;
    }

    logging::Info("mash: press history advanced at the native 60 Hz rate");
    return true;
}

void mgs4::LogMashCounters(double intervalSeconds)
{
    static uint64_t lastMash = 0, lastHeld = 0;

    const uint64_t mash = g_mashFrames.load(std::memory_order_relaxed);
    const uint64_t held = g_heldFrames.load(std::memory_order_relaxed);
    if (mash == lastMash)
        return;

    const double seconds = intervalSeconds > 0.0 ? intervalSeconds : 1.0;
    logging::Info("survey: mash prompt {:.0f}/s, of which held {:.0f}/s",
                  static_cast<double>(mash - lastMash) / seconds,
                  static_cast<double>(held - lastHeld) / seconds);
    lastMash = mash;
    lastHeld = held;
}
