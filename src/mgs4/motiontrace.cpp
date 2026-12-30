#include "mgs4/motiontrace.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "core/codescan.h"
#include "core/module.h"

#include <safetyhook.hpp>

namespace
{
    constexpr int32_t kMaximumJoints = 256;
    constexpr size_t kMaximumPalettes = 128;

    // A palette not reported by its hook for this many frames is no longer
    // read: its owner may have been freed.
    constexpr uint64_t kStaleFrames = 2;

    // Per-frame movement below this is treated as standing still, so noise in
    // a resting bone does not count as reversals. World units are large (a
    // character is around 1800 tall), so this is a fraction of a millimetre.
    constexpr float kMovingThreshold = 0.05f;

    struct JointTrack
    {
        float position[3]{};
        float velocity[3]{};
        bool seen = false;
        uint32_t reversals = 0;
        uint32_t changes = 0;
        double travel = 0.0;
    };

    struct PaletteTrack
    {
        const float* palette = nullptr;
        int32_t count = 0;
        std::string kind;
        const void* owner = nullptr;
        uint64_t lastNoted = 0;
        std::vector<JointTrack> joints;
    };

    std::mutex g_mutex;
    std::unordered_map<const void*, PaletteTrack> g_palettes;
    std::atomic<uint64_t> g_frame{0};
    std::atomic<uint64_t> g_framesTracked{0};

    // Hardware watchpoint state.
    std::atomic<uintptr_t> g_watchApplied{0};
    PVOID g_handler = nullptr;

    struct WriterSlot
    {
        std::atomic<uintptr_t> rip{0};
        // The writer's caller and its caller, from unwinding the trapped
        // context once and twice. Recorded on first hit.
        std::atomic<uintptr_t> caller{0};
        std::atomic<uintptr_t> caller2{0};
        std::atomic<uint64_t> hits{0};
        uint64_t last = 0;
    };
    constexpr size_t kWriterSlots = 64;
    WriterSlot g_writers[kWriterSlots];
    std::atomic<uint64_t> g_writerOverflow{0};

    // Walks one frame up from a context using the image's unwind data.
    bool UnwindOnce(CONTEXT& context)
    {
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION function = ::RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
        if (!function)
        {
            // A leaf: the return address is on top of the stack.
            context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
            context.Rsp += 8;
            return context.Rip != 0;
        }
        PVOID handlerData = nullptr;
        DWORD64 establisher = 0;
        ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context,
                           &handlerData, &establisher, nullptr);
        return context.Rip != 0;
    }

    void RecordWriter(uintptr_t rip, const CONTEXT* trapped)
    {
        const size_t start = (rip * 2654435761u) % kWriterSlots;
        for (size_t i = 0; i < kWriterSlots; ++i)
        {
            WriterSlot& slot = g_writers[(start + i) % kWriterSlots];
            uintptr_t expected = 0;
            if (slot.rip.load(std::memory_order_relaxed) == rip ||
                slot.rip.compare_exchange_strong(expected, rip, std::memory_order_relaxed) ||
                expected == rip)
            {
                if (slot.hits.fetch_add(1, std::memory_order_relaxed) % 64 == 0 && trapped)
                {
                    CONTEXT copy = *trapped;
                    if (UnwindOnce(copy))
                    {
                        slot.caller.store(static_cast<uintptr_t>(copy.Rip));
                        if (UnwindOnce(copy))
                            slot.caller2.store(static_cast<uintptr_t>(copy.Rip));
                    }
                }
                return;
            }
        }
        g_writerOverflow.fetch_add(1, std::memory_order_relaxed);
    }

    LONG CALLBACK WatchHandler(EXCEPTION_POINTERS* info)
    {
        if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
            return EXCEPTION_CONTINUE_SEARCH;

        // Under Wine the context does not always report which breakpoint fired
        // in Dr6, so while a watch is set every single-step trap is taken to
        // be ours: the game does not single-step itself.
        CONTEXT* context = info->ContextRecord;
        if ((context->Dr6 & 0x1) == 0 && g_watchApplied.load(std::memory_order_relaxed) == 0)
            return EXCEPTION_CONTINUE_SEARCH;

        // A data breakpoint traps after the write, so Rip is the instruction
        // following the one that wrote.
        RecordWriter(static_cast<uintptr_t>(context->Rip), context);
        context->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // Puts the watchpoint (or none, for address 0) into every thread of the
    // process except this one.
    void ApplyWatch(uintptr_t address)
    {
        const DWORD self = ::GetCurrentThreadId();
        const DWORD process = ::GetCurrentProcessId();
        HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
            return;

        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        unsigned applied = 0;
        for (BOOL more = ::Thread32First(snapshot, &entry); more;
             more = ::Thread32Next(snapshot, &entry))
        {
            if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self)
                continue;

            HANDLE thread = ::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                                             THREAD_SUSPEND_RESUME,
                                         FALSE, entry.th32ThreadID);
            if (!thread)
                continue;

            if (::SuspendThread(thread) != static_cast<DWORD>(-1))
            {
                CONTEXT context{};
                context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (::GetThreadContext(thread, &context))
                {
                    context.Dr0 = address;
                    // L0 enable, R/W0 = 01 (write), LEN0 = 11 (4 bytes).
                    context.Dr7 = address ? (context.Dr7 & ~0xF0003ull) | 0xD0001ull
                                          : context.Dr7 & ~0xF0003ull;
                    context.Dr6 = 0;
                    if (::SetThreadContext(thread, &context))
                        ++applied;
                }
                ::ResumeThread(thread);
            }
            ::CloseHandle(thread);
        }
        ::CloseHandle(snapshot);

        if (address)
            logging::Info("motion: watching writes to {:#x} in {} threads", address, applied);
        else
            logging::Info("motion: watchpoint cleared in {} threads", applied);
    }
} // namespace

void mgs4::motion_trace::NotePalette(const void* palette, int32_t count, const char* kind,
                                     const void* owner)
{
    if (!palette || count <= 0 || !config::Get().motionTrace)
        return;

    std::lock_guard<std::mutex> guard(g_mutex);
    auto found = g_palettes.find(palette);
    if (found == g_palettes.end())
    {
        if (g_palettes.size() >= kMaximumPalettes)
            return;
        found = g_palettes.emplace(palette, PaletteTrack{}).first;
    }

    PaletteTrack& track = found->second;
    const int32_t clamped = (std::min)(count, kMaximumJoints);
    if (track.palette != palette || track.count != clamped)
    {
        track.palette = static_cast<const float*>(palette);
        track.count = clamped;
        track.joints.assign(static_cast<size_t>(clamped), JointTrack{});
    }
    track.kind = kind;
    track.owner = owner;
    track.lastNoted = g_frame.load(std::memory_order_relaxed);
}

void mgs4::motion_trace::OnFrame()
{
    const uint64_t frame = g_frame.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!config::Get().motionTrace)
        return;

    std::lock_guard<std::mutex> guard(g_mutex);
    g_framesTracked.fetch_add(1, std::memory_order_relaxed);
    for (auto& [key, track] : g_palettes)
    {
        if (frame - track.lastNoted > kStaleFrames)
        {
            for (JointTrack& joint : track.joints)
                joint.seen = false;
            continue;
        }

        // Relative to the palette's first joint, so the whole character
        // moving does not count.
        const float* base = track.palette + 12;
        for (int32_t i = 0; i < track.count; ++i)
        {
            const float* translation = track.palette + static_cast<size_t>(i) * 16 + 12;
            float position[3];
            for (int c = 0; c < 3; ++c)
                position[c] = translation[c] - base[c];

            JointTrack& joint = track.joints[static_cast<size_t>(i)];
            if (!std::isfinite(position[0]) || !std::isfinite(position[1]) ||
                !std::isfinite(position[2]))
            {
                joint.seen = false;
                continue;
            }

            if (joint.seen)
            {
                float velocity[3];
                double speed = 0.0, previous = 0.0, dot = 0.0;
                for (int c = 0; c < 3; ++c)
                {
                    velocity[c] = position[c] - joint.position[c];
                    speed += static_cast<double>(velocity[c]) * velocity[c];
                    previous += static_cast<double>(joint.velocity[c]) * joint.velocity[c];
                    dot += static_cast<double>(velocity[c]) * joint.velocity[c];
                }
                speed = std::sqrt(speed);
                previous = std::sqrt(previous);
                if (speed > kMovingThreshold && previous > kMovingThreshold && dot < 0.0)
                    ++joint.reversals;
                if (speed > 1e-4)
                    ++joint.changes;
                joint.travel += speed;
                std::memcpy(joint.velocity, velocity, sizeof(velocity));
            }
            std::memcpy(joint.position, position, sizeof(position));
            joint.seen = true;
        }
    }
}

void mgs4::motion_trace::Log(double intervalSeconds)
{
    const config::Settings& settings = config::Get();

    // Keep the watchpoint in step with the ini, and re-apply it so threads
    // created since the last pass are covered too.
    const uintptr_t wanted = settings.watchAddress;
    if (wanted != 0 || g_watchApplied.load() != 0)
    {
        if (wanted != g_watchApplied.load())
        {
            for (WriterSlot& slot : g_writers)
            {
                slot.rip.store(0);
                slot.hits.store(0);
                slot.last = 0;
            }
        }
        // Published before the threads are armed and cleared only after they
        // are disarmed, so the handler never sees a trap it does not expect.
        if (wanted != 0)
            g_watchApplied.store(wanted);
        ApplyWatch(wanted);
        g_watchApplied.store(wanted);
    }

    if (wanted != 0)
    {
        struct Writer
        {
            double perSecond;
            uintptr_t rip, caller, caller2;
        };
        std::vector<Writer> writers;
        for (WriterSlot& slot : g_writers)
        {
            const uintptr_t rip = slot.rip.load(std::memory_order_relaxed);
            if (!rip)
                continue;
            const uint64_t hits = slot.hits.load(std::memory_order_relaxed);
            const double perSecond =
                intervalSeconds > 0.0 ? static_cast<double>(hits - slot.last) / intervalSeconds : 0.0;
            slot.last = hits;
            if (perSecond > 0.0)
                writers.push_back({perSecond, rip, slot.caller.load(), slot.caller2.load()});
        }
        std::sort(writers.begin(), writers.end(),
                  [](const Writer& a, const Writer& b) { return a.perSecond > b.perSecond; });
        std::string line;
        const uintptr_t base = module_info::Base();
        const auto name = [base](uintptr_t address) {
            return address >= base && address < base + 0x10000000
                       ? std::format("{:#x}", address - base + 0x140000000ull)
                       : std::format("[{:#x}]", address);
        };
        for (const Writer& writer : writers)
        {
            line += std::format(" {}={:.0f}/s (from {} < {})", name(writer.rip), writer.perSecond,
                                name(writer.caller), name(writer.caller2));
        }
        logging::Info("motion: writers of {:#x}:{}", wanted, line.empty() ? " none" : line);
    }

    if (!settings.motionTrace)
        return;

    struct Row
    {
        double changes;
        double reversals;
        double travel;
        std::string kind;
        const void* owner;
        const float* palette;
        int32_t index;
    };
    std::vector<Row> rows;
    {
        std::lock_guard<std::mutex> guard(g_mutex);
        const uint64_t frame = g_frame.load(std::memory_order_relaxed);
        for (auto it = g_palettes.begin(); it != g_palettes.end();)
        {
            PaletteTrack& track = it->second;
            if (frame - track.lastNoted > 600)
            {
                it = g_palettes.erase(it);
                continue;
            }
            for (int32_t i = 0; i < track.count; ++i)
            {
                JointTrack& joint = track.joints[static_cast<size_t>(i)];
                if (joint.changes > 0)
                {
                    rows.push_back({joint.changes / intervalSeconds,
                                    joint.reversals / intervalSeconds,
                                    joint.travel / intervalSeconds, track.kind, track.owner,
                                    track.palette, i});
                }
                joint.reversals = 0;
                joint.changes = 0;
                joint.travel = 0.0;
            }
            ++it;
        }
    }

    // In a cutscene the animation moves bones 60 times a second. A bone that
    // changes much more often than that is being moved by something that runs
    // every frame, which is what to look for. Ranked by change rate, then by
    // reversals.
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.changes != b.changes ? a.changes > b.changes : a.reversals > b.reversals;
    });
    size_t fast = 0;
    for (const Row& row : rows)
        fast += row.changes > 90.0 ? 1 : 0;
    logging::Info("motion: {} palettes tracked, {} moving joints, {} changing over 90/s",
                  g_palettes.size(), rows.size(), fast);
    std::unordered_map<const float*, int> perPalette;
    size_t shown = 0;
    for (const Row& row : rows)
    {
        if (shown >= 16)
            break;
        if (++perPalette[row.palette] > 4)
            continue;
        ++shown;
        const float* translation = row.palette + static_cast<size_t>(row.index) * 16 + 12;
        logging::Info("motion:   changes {:.0f}/s, reversals {:.0f}/s, travel {:.0f}/s: {} {} "
                      "palette {} joint {} (translation at {})",
                      row.changes, row.reversals, row.travel, row.kind, row.owner,
                      static_cast<const void*>(row.palette), row.index,
                      static_cast<const void*>(translation));
    }
}

namespace
{
    // The routine that builds a character's bone palette from its animation
    // each frame: its second argument points at the skeleton, which holds the
    // palette at +0x100 and its bone count at +0xCC. Hooked so the tracer sees
    // every animated skeleton, not only those with cloth or hair.
    constexpr const char* kSkeletonBuildSignature =
        "48 8B C4 48 89 58 18 48 89 70 20 41 56 48 81 EC 90 00 00 00 F3 41 0F 10 50 5C";
    SafetyHookInline g_skeletonBuild{};

    uint64_t __fastcall SkeletonBuildHook(void* a, uint8_t** skeletonRef, void* c, void* d)
    {
        const uint64_t result = g_skeletonBuild.unsafe_call<uint64_t>(a, skeletonRef, c, d);
        if (skeletonRef && config::Get().motionTrace)
        {
            const uint8_t* skeleton = *skeletonRef;
            if (skeleton)
            {
                mgs4::motion_trace::NotePalette(
                    *reinterpret_cast<const void* const*>(skeleton + 0x100),
                    *reinterpret_cast<const int32_t*>(skeleton + 0xCC), "skeleton", skeleton);
            }
        }
        return result;
    }
} // namespace

bool mgs4::motion_trace::Install()
{
    if (uint8_t* build = codescan::FindUnique("motion", "skeletonBuild", kSkeletonBuildSignature))
    {
        g_skeletonBuild =
            safetyhook::create_inline(build, reinterpret_cast<void*>(&SkeletonBuildHook));
    }

    g_handler = ::AddVectoredExceptionHandler(1, &WatchHandler);
    if (!g_handler)
    {
        logging::Error("motion: could not install the watchpoint handler");
        return false;
    }
    return true;
}
