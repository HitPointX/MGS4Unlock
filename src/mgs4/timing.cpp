#include "mgs4/timing.h"

#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <iterator>
#include <string>
#include <cstdint>

#include <windows.h>

#include <safetyhook.hpp>

#include "core/codescan.h"
#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/cloth.h"
#include "mgs4/frametiming.h"

// MGS4 drives most of its gameplay from a real frame delta, which is why raising
// the framerate leaves movement, animation and audio behaving correctly. Its
// cutscene playback ("polygon demos") is the exception: that system advances by
// a whole 60 Hz tick per call, so at 120 fps it runs at double speed and then
// stalls periodically as it resynchronises against the audio.
//
// The engine already tracks how many 60 Hz ticks a frame covered. At 120 fps
// that counter is non-zero on roughly every other frame and zero in between.
// Gating the cutscene update on it lets the cutscene advance at its native
// 60 Hz while everything else keeps rendering at full rate. We do not cap the
// framerate.
//
// Gating the whole update is right for playback and wrong for three things the
// update also does, each of which has its own handling below:
//
//   Control messages. Pause, resume and the other playback commands arrive as
//   actor messages addressed to the cutscene. The message buffers rotate every
//   rendered frame, so a command sent on a frame the update was gated out of
//   is simply gone. Pausing a cutscene above 60 fps could be ignored, and a
//   paused one could refuse to resume. Messages on gated frames are now
//   collected and handed to the next update that runs.
//
//   Pause bookkeeping. While paused, the update accumulates how much time has
//   passed, so the timeline can be shifted by exactly that much on resume. It
//   accumulates real per-frame time, not 60 Hz ticks, so skipping three frames
//   in four at 240 fps recorded a quarter of the pause and the cutscene jumped
//   ahead of its audio on resume. The paused path now runs every frame.
//
//   Timeline resets. When the update restarts its timeline it re-bases against
//   the current frame timing. That has no reason to wait for a 60 Hz boundary
//   and is now allowed through on any frame.

namespace
{
    // Polls the actor message queue for one recipient. Returns the number of
    // records and points the second argument at them.
    constexpr const char* kActorMessagePollSignature =
        "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 "
        "48 83 EC 20 4C 8B E2";

    // How far into the cutscene update to look for the fields it uses. It is
    // a long function; the patterns are specific to one displacement each.
    constexpr size_t kCutscenePrologueWindow = 0x40;
    constexpr size_t kCutsceneUpdateWindow = 0xC00;

    // The reset flag sits this far before the pause state, in both builds the
    // offsets are known for. Used only as a candidate: it is accepted only if
    // the update both tests it and sets it to one.
    constexpr ptrdiff_t kResetBeforePaused = 0x18;

    // Each message record is 0x18 bytes with a pointer to its payload at +8,
    // and the cutscene reads only the first int of the payload: the command.
    constexpr size_t kMessageRecordSize = 0x18;
    constexpr ptrdiff_t kMessagePayloadOffset = 0x08;
    constexpr size_t kPendingCapacity = 16;

    // Offsets into the cutscene object, resolved from the update's code.
    struct DemoFields
    {
        ptrdiff_t messageKey = 0;
        ptrdiff_t paused = 0;
        ptrdiff_t timelineReset = 0;
        ptrdiff_t countdown = 0;
    };

    DemoFields g_fields{};
    bool g_fieldsValid = false;

    using ActorMessagePollFn = int32_t(__fastcall*)(uint32_t key, uint8_t** records);

    const int32_t* g_frameTickDelta60 = nullptr;
    SafetyHookInline g_polygonDemoUpdate{};
    SafetyHookInline g_actorMessagePoll{};

    std::atomic<uint64_t> g_demoCalls{0};
    std::atomic<uint64_t> g_demoSkipped{0};
    std::atomic<uint64_t> g_demoResets{0};
    std::atomic<uint64_t> g_demoPausedRuns{0};
    std::atomic<uint64_t> g_messagesHeld{0};
    std::atomic<uint64_t> g_messagesDelivered{0};

    // Set whenever the cutscene system actually advances, cleared by the frame
    // update. Cloth uses this to decide what rate to run at: during a cutscene
    // the animation that moves a garment's anchor points advances at 60 Hz, so
    // cloth simulated at the full frame rate takes several steps against
    // anchors that have not moved and then lurches when they do.
    std::atomic<bool> g_cutsceneAdvancing{false};
    std::atomic<uint64_t> g_lastDemoRunTick{0};

    // Messages held over from gated frames. Thread local because the cutscene
    // update, and the poll it makes, both run on whichever thread updates it,
    // and the poll hook only acts on the thread that set it up.
    struct PendingMessages
    {
        uintptr_t demo = 0;
        uint32_t key = 0;
        size_t count = 0;
        std::array<int32_t, kPendingCapacity> commands{};
    };

    thread_local PendingMessages t_pending{};
    thread_local uint8_t* t_activeDemo = nullptr;
    thread_local bool t_holdMessages = false;

    // The merged record list handed back to the cutscene. It only has to
    // outlive the one update that reads it.
    alignas(8) thread_local std::array<uint8_t, kPendingCapacity * kMessageRecordSize> t_records{};
    thread_local std::array<int32_t, kPendingCapacity> t_payloads{};

    // True on frames where the engine's 60 Hz clock actually advanced. Anything
    // gated on this runs at its native rate no matter how fast we render.
    bool IsNativeTick()
    {
        return g_frameTickDelta60 == nullptr || *g_frameTickDelta60 != 0;
    }

    template <typename T>
    T& Field(uint8_t* demo, ptrdiff_t offset)
    {
        return *reinterpret_cast<T*>(demo + offset);
    }

    void MarkAdvancing()
    {
        g_lastDemoRunTick.store(::GetTickCount64(), std::memory_order_relaxed);
        g_cutsceneAdvancing.store(true, std::memory_order_relaxed);
    }

    int32_t __fastcall ActorMessagePollHook(uint32_t key, uint8_t** records)
    {
        int32_t count = g_actorMessagePoll.unsafe_call<int32_t>(key, records);

        uint8_t* demo = t_activeDemo;
        if (!demo || !records || key != Field<uint32_t>(demo, g_fields.messageKey))
            return count;

        PendingMessages& pending = t_pending;
        if (pending.count != 0 &&
            (pending.demo != reinterpret_cast<uintptr_t>(demo) || pending.key != key))
            pending = {};

        if (t_holdMessages)
        {
            // Collect rather than deliver. The update this poll belongs to is
            // not one that advances playback, so the next one that does gets
            // these instead.
            if (count > 0 && *records)
            {
                if (pending.count == 0)
                {
                    pending.demo = reinterpret_cast<uintptr_t>(demo);
                    pending.key = key;
                }

                for (int32_t i = 0; i < count && pending.count < kPendingCapacity; ++i)
                {
                    const uint8_t* record = *records + static_cast<size_t>(i) * kMessageRecordSize;
                    const auto* payload =
                        *reinterpret_cast<const int32_t* const*>(record + kMessagePayloadOffset);
                    if (!payload)
                        continue;
                    pending.commands[pending.count++] = *payload;
                    g_messagesHeld.fetch_add(1, std::memory_order_relaxed);
                }
            }

            *records = nullptr;
            return 0;
        }

        if (pending.count == 0)
            return count;

        const size_t native = count > 0 ? static_cast<size_t>(count) : 0;
        if ((native != 0 && !*records) || native + pending.count > kPendingCapacity)
        {
            // Not enough room to append. Deliver this frame's messages as they
            // are and keep the held ones for the next update.
            return count;
        }

        t_records.fill(0);
        if (native != 0)
            std::memcpy(t_records.data(), *records, native * kMessageRecordSize);

        for (size_t i = 0; i < pending.count; ++i)
        {
            const size_t slot = native + i;
            t_payloads[slot] = pending.commands[i];
            int32_t* payload = &t_payloads[slot];
            std::memcpy(t_records.data() + slot * kMessageRecordSize + kMessagePayloadOffset,
                        &payload, sizeof(payload));
        }

        g_messagesDelivered.fetch_add(pending.count, std::memory_order_relaxed);
        count = static_cast<int32_t>(native + pending.count);
        *records = t_records.data();
        pending = {};
        return count;
    }

    // Runs the original update with the poll hook pointed at this cutscene.
    void RunUpdate(uint8_t* demo, bool holdMessages)
    {
        uint8_t* const previousDemo = t_activeDemo;
        const bool previousHold = t_holdMessages;
        t_activeDemo = g_fieldsValid ? demo : nullptr;
        t_holdMessages = holdMessages;

        g_polygonDemoUpdate.unsafe_call(demo);

        t_activeDemo = previousDemo;
        t_holdMessages = previousHold;
    }

    // Drains this frame's messages for the cutscene without running it.
    void HoldMessages(uint8_t* demo)
    {
        const uint32_t key = Field<uint32_t>(demo, g_fields.messageKey);
        if (key == 0)
            return;

        uint8_t* const previousDemo = t_activeDemo;
        const bool previousHold = t_holdMessages;
        t_activeDemo = demo;
        t_holdMessages = true;

        uint8_t* records = nullptr;
        ActorMessagePollHook(key, &records);

        t_activeDemo = previousDemo;
        t_holdMessages = previousHold;
    }

    void __fastcall PolygonDemoUpdateHook(uint8_t* demo)
    {
        g_demoCalls.fetch_add(1, std::memory_order_relaxed);

        if (IsNativeTick())
        {
            MarkAdvancing();
            RunUpdate(demo, false);
            return;
        }

        if (!demo || !g_fieldsValid)
        {
            g_demoSkipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        if (Field<int32_t>(demo, g_fields.timelineReset) != 0)
        {
            // A restart re-bases against the current time; held commands
            // belong to the timeline being discarded.
            t_pending = {};
            g_demoResets.fetch_add(1, std::memory_order_relaxed);
            MarkAdvancing();
            RunUpdate(demo, false);
            return;
        }

        if (Field<int32_t>(demo, g_fields.paused) != 0)
        {
            // Keep the pause clock running on every frame. The countdown at
            // the top of the update is 60 Hz work, so it is held at zero for
            // this call, which makes the update skip it, and restored after.
            // Commands are held for the next native update so that a resume
            // still lands on a 60 Hz boundary.
            g_demoPausedRuns.fetch_add(1, std::memory_order_relaxed);
            int32_t& countdown = Field<int32_t>(demo, g_fields.countdown);
            const int32_t saved = countdown;
            countdown = 0;
            RunUpdate(demo, true);
            countdown = saved;
            return;
        }

        g_demoSkipped.fetch_add(1, std::memory_order_relaxed);
        HoldMessages(demo);
    }

    // Finds the cutscene object's fields from the update's own code. Each one
    // is either read straight out of an instruction or confirmed by finding
    // the instructions that use it, so nothing here is a guess carried over
    // from another build.
    bool ResolveDemoFields(uint8_t* update, uint8_t* poll)
    {
        DemoFields fields{};

        // mov ecx, [rcx + disp32] is the first field the update touches: the
        // countdown. It is confirmed by the subtraction of the 60 Hz tick
        // from the same field: sub [rdi + disp32], eax.
        uint8_t* countdownLoad = codescan::FindOnceIn(update, kCutscenePrologueWindow, "8B 89");
        if (!countdownLoad)
            return false;
        std::memcpy(&fields.countdown, countdownLoad + 2, sizeof(int32_t));

        // The poll call, and the key loaded for it: mov ecx, [rdi + disp32]
        // shortly before call poll.
        uint8_t* call = nullptr;
        for (size_t i = 0; i + 5 <= kCutsceneUpdateWindow; ++i)
        {
            uint8_t* p = update + i;
            if (p[0] == 0xE8 && memory::ResolveRipRelative(p + 1, p + 5) == poll)
            {
                call = p;
                break;
            }
        }
        if (!call)
            return false;

        uint8_t* keyLoad = codescan::FindOnceIn(call - 0x20, 0x20, "8B 8F");
        if (!keyLoad)
            return false;
        int32_t key = 0;
        std::memcpy(&key, keyLoad + 2, sizeof(key));
        fields.messageKey = key;

        // The pause command sets the state to one: mov [rbx + disp32], r12d,
        // with r12d holding one throughout the message loop.
        uint8_t* pauseStore = codescan::FindOnceIn(call, 0x100, "44 89 A3");
        if (!pauseStore)
            return false;
        int32_t paused = 0;
        std::memcpy(&paused, pauseStore + 3, sizeof(paused));
        fields.paused = paused;
        fields.timelineReset = fields.paused - kResetBeforePaused;

        // Confirmations, by exact displacement.
        const auto disp = [](uint8_t* out, const char* prefix, ptrdiff_t value, const char* suffix) {
            std::string text(prefix);
            const auto v = static_cast<uint32_t>(value);
            for (int b = 0; b < 4; ++b)
                text += std::format(" {:02X}", (v >> (8 * b)) & 0xFF);
            text += suffix;
            return codescan::CountIn(out, kCutsceneUpdateWindow, text) != 0;
        };

        const bool countdownUsed = disp(update, "29 87", fields.countdown, "");
        const bool pausedTested = disp(update, "39 B7", fields.paused, "");
        const bool resetTested = disp(update, "39 B7", fields.timelineReset, "");
        const bool resetSet = disp(update, "C7 87", fields.timelineReset, " 01 00 00 00");

        logging::Info("timing: cutscene fields: key +{:#x}, paused +{:#x}, reset +{:#x}, countdown "
                      "+{:#x} (confirmed {}/{}/{}/{})",
                      fields.messageKey, fields.paused, fields.timelineReset, fields.countdown,
                      countdownUsed, pausedTested, resetTested, resetSet);

        if (!countdownUsed || !pausedTested || !resetTested || !resetSet)
            return false;

        g_fields = fields;
        return true;
    }

    // Observation only. MGS4 runs several independent cloth solvers and which
    // one drives a given garment is not obvious from looking at it, so rather
    // than guess, these hooks call the original unconditionally and just report
    // what they are handling. Each solver identifies its instances by a size
    // field, so logging the distinct values seen tells us how many instances are
    // live and lets a specific garment be matched to a specific solver.
    constexpr ptrdiff_t kJacketPointCountOffset = 0x00;

    SafetyHookInline g_directJacketUpdate{};

    std::atomic<uint64_t> g_jacketCalls{0};
    std::atomic<uint32_t> g_seenJacketPoints[8]{};

    // Records a value if it has not been seen before. Small fixed table: we only
    // care about the handful of distinct instance sizes in play.
    void RecordDistinct(std::atomic<uint32_t>* table, size_t count, uint32_t value)
    {
        if (value == 0)
            return;

        for (size_t i = 0; i < count; ++i)
        {
            uint32_t existing = table[i].load(std::memory_order_relaxed);
            if (existing == value)
                return;
            if (existing == 0 &&
                table[i].compare_exchange_strong(existing, value, std::memory_order_relaxed))
                return;
        }
    }

    void __fastcall DirectJacketUpdateHook(uint8_t* jacket, uint8_t* context)
    {
        g_jacketCalls.fetch_add(1, std::memory_order_relaxed);
        if (jacket)
        {
            RecordDistinct(g_seenJacketPoints, std::size(g_seenJacketPoints),
                           *reinterpret_cast<uint16_t*>(jacket + kJacketPointCountOffset));
        }

        // Its caller already passes a correct per-frame delta, in gameplay and
        // in cutscenes alike, so the step it is handed needs no adjustment.
        //
        // Three things were tried here and all made it worse: skipping calls,
        // which loses bookkeeping the renderer depends on and leaves the jacket
        // doubled; substituting a fixed 60 Hz step, which over-advances it; and
        // holding the step near zero on frames that should not advance, which
        // destabilises the solver because it divides by that value.
        //
        // What it actually needed was to stop inheriting cloth's treatment. Its
        // update runs nested inside the cloth scope, so the shared task timing
        // hook was applying cloth's step to it. Marking the scope is the whole
        // fix; see the jacket check in the task timing hook.
        if (config::Get().freezeSolver == config::Settings::Solver::Jacket)
            return;

        mgs4::EnterJacketScope(true);
        g_directJacketUpdate.unsafe_call(jacket, context);
        mgs4::EnterJacketScope(false);
    }
} // namespace

bool mgs4::InstallCutsceneTimingFix()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid())
    {
        logging::Error("timing: the frame timing struct is unavailable");
        return false;
    }

    g_frameTickDelta60 = timing.tickDelta60;
    uint8_t* update = timing.cutsceneUpdate;

    // The message, pause and reset handling. Optional: if any field cannot be
    // confirmed the gate still works, it just goes back to dropping commands
    // that arrive on gated frames.
    uint8_t* poll = codescan::FindUnique("timing", "actorMessagePoll", kActorMessagePollSignature);
    if (poll && ResolveDemoFields(update, poll))
    {
        g_actorMessagePoll =
            safetyhook::create_inline(poll, reinterpret_cast<void*>(&ActorMessagePollHook));
        g_fieldsValid = static_cast<bool>(g_actorMessagePoll);
    }

    if (!g_fieldsValid)
        logging::Warn("timing: cutscene commands, pause and resets will not be carried across "
                      "gated frames");

    g_polygonDemoUpdate = safetyhook::create_inline(update,
                                                    reinterpret_cast<void*>(&PolygonDemoUpdateHook));
    if (!g_polygonDemoUpdate)
    {
        logging::Error("timing: failed to hook the cutscene update");
        g_frameTickDelta60 = nullptr;
        return false;
    }

    logging::Info("timing: cutscene playback gated to its native 60 Hz tick{}",
                  g_fieldsValid ? ", with commands, pause and resets carried across" : "");
    return true;
}

bool mgs4::InstallClothDiagnostics()
{
    constexpr const char* kDirectJacketSignature =
        "48 8B C4 55 53 48 8D A8 78 FE FF FF 48 81 EC 78 02 00 00 4C 8B 89 58 04 00 00 "
        "48 8B D9";

    uint8_t* jacket = codescan::FindUnique("timing", "directJacketUpdate", kDirectJacketSignature);
    if (!jacket)
        return false;

    g_directJacketUpdate =
        safetyhook::create_inline(jacket, reinterpret_cast<void*>(&DirectJacketUpdateHook));
    if (!g_directJacketUpdate)
    {
        logging::Error("timing: failed to hook the direct-jacket update");
        return false;
    }

    // The hair solver is hooked by the cloth module, which needs it functionally.
    logging::Info("timing: cloth diagnostics installed (observation only)");
    return true;
}

void mgs4::LogTimingCounters(double intervalSeconds)
{
    static uint64_t lastDemo = 0, lastDemoGated = 0, lastJacket = 0, lastPaused = 0;

    const uint64_t demo = g_demoCalls.load(std::memory_order_relaxed);
    const uint64_t demoGated = g_demoSkipped.load(std::memory_order_relaxed);
    const uint64_t paused = g_demoPausedRuns.load(std::memory_order_relaxed);
    const uint64_t jacket = g_jacketCalls.load(std::memory_order_relaxed);

    const auto rate = [intervalSeconds](uint64_t now, uint64_t& last) {
        const double per = intervalSeconds > 0.0
                               ? static_cast<double>(now - last) / intervalSeconds
                               : 0.0;
        last = now;
        return per;
    };

    const double demoRate = rate(demo, lastDemo);
    const double demoGatedRate = rate(demoGated, lastDemoGated);
    const double pausedRate = rate(paused, lastPaused);
    const double jacketRate = rate(jacket, lastJacket);

    if (demo != 0)
    {
        // "ran" is the rate that actually advances the cutscene. Anything driven
        // by cutscene animation should be moving at this rate, not the frame
        // rate. Paused updates run every frame but do not advance playback.
        logging::Info("survey: cutscene ran {:.0f}/s (gated {:.0f}/s, paused {:.0f}/s), "
                      "commands held {} delivered {}, resets {}",
                      demoRate - demoGatedRate - pausedRate, demoGatedRate, pausedRate,
                      g_messagesHeld.load(std::memory_order_relaxed),
                      g_messagesDelivered.load(std::memory_order_relaxed),
                      g_demoResets.load(std::memory_order_relaxed));
    }

    if (jacket != 0)
    {
        std::string sizes;
        for (const auto& slot : g_seenJacketPoints)
        {
            const uint32_t value = slot.load(std::memory_order_relaxed);
            if (value == 0)
                break;
            if (!sizes.empty())
                sizes += ", ";
            sizes += std::to_string(value);
        }
        logging::Info("survey: direct jacket {:.0f}/s, instance sizes: {}", jacketRate,
                      sizes.empty() ? "none" : sizes);
    }
}

bool mgs4::IsCutsceneAdvancing()
{
    if (!g_cutsceneAdvancing.load(std::memory_order_relaxed))
        return false;

    // The flag is sticky, so it needs a timeout or it would stay set for the
    // rest of the session once a cutscene had played. A cutscene that is
    // running updates far more often than this.
    constexpr uint64_t kStaleAfterMs = 250;
    const uint64_t last = g_lastDemoRunTick.load(std::memory_order_relaxed);
    if (::GetTickCount64() - last > kStaleAfterMs)
    {
        g_cutsceneAdvancing.store(false, std::memory_order_relaxed);
        return false;
    }

    return true;
}
