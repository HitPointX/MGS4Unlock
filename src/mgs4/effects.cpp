#include "mgs4/effects.h"

#include <atomic>
#include <cstdint>

#include <safetyhook.hpp>

#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/frametiming.h"

namespace
{
    // The burst's two exit tests, in the breaking object's update:
    //   cmp [rsi+?], r12d / jne end / comiss xmm1, [0.15] / jae end / lea rcx
    constexpr const char* kDebrisSignature =
        "44 39 A6 ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? 0F 2F 0D ?? ?? ?? ?? 0F 83 ?? ?? ?? ?? 48 8D 0D";

    // Creates a fragment effect. Returns its handle, or null on failure, which
    // callers already allow for.
    constexpr const char* kCreateSignature =
        "48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20 57 41 54 41 55 41 56 41 57 "
        "48 81 EC A0 00 00 00 FF 05 ?? ?? ?? ?? 33 FF 48 39 3D";

    // Inside the pool's allocator:
    //   cmp byte [initialised], 0 / lea rax, [first slot's id] / ... / mov ecx, 0xFFFF
    constexpr const char* kPoolSignature =
        "80 3D ?? ?? ?? ?? 00 48 8D 05 ?? ?? ?? ?? 8B F1 48 8B FA B9 FF FF 00 00";

    // Slot 0 is never handed out. A free slot's id is 0xFFFF.
    constexpr size_t kPoolSlots = 1023;
    constexpr size_t kPoolStride = 0x18;
    constexpr uint16_t kFreeSlot = 0xFFFF;

    // Kept back for everything else that allocates from the pool, none of which
    // survives running out.
    constexpr size_t kReservedSlots = 64;

    SafetyHookMid g_debris{};
    SafetyHookInline g_create{};
    const int32_t* g_frameTickDelta60 = nullptr;
    uintptr_t g_debrisEnd = 0;
    const uint8_t* g_poolInitialised = nullptr;
    const uint8_t* g_poolSlots = nullptr;

    std::atomic<uint64_t> g_created{0};
    std::atomic<uint64_t> g_declined{0};
    std::atomic<uint64_t> g_burstsGated{0};
    std::atomic<size_t> g_peakUsed{0};

    void DebrisHook(SafetyHookContext& ctx)
    {
        if (!config::Get().gateDebris || *g_frameTickDelta60 != 0)
            return;

        // Absolute, because ctx.rip is a trampoline address on entry.
        g_burstsGated.fetch_add(1, std::memory_order_relaxed);
        ctx.rip = g_debrisEnd;
    }

    size_t CountUsedSlots()
    {
        // Until the first allocation the ids are zero rather than free.
        if (*g_poolInitialised == 0)
            return 0;

        size_t used = 0;
        for (size_t i = 0; i < kPoolSlots; ++i)
        {
            if (*reinterpret_cast<const uint16_t*>(g_poolSlots + i * kPoolStride) != kFreeSlot)
                ++used;
        }
        return used;
    }

    // The second argument is a float, so it arrives in xmm1.
    void* __fastcall CreateHook(void* parameters, float value)
    {
        const size_t used = CountUsedSlots();
        if (used > g_peakUsed.load(std::memory_order_relaxed))
            g_peakUsed.store(used, std::memory_order_relaxed);

        if (kPoolSlots - used <= kReservedSlots)
        {
            if (g_declined.fetch_add(1, std::memory_order_relaxed) == 0)
                logging::Warn("effects: {} of {} index buffers in use, declining new effects",
                              used, kPoolSlots);
            return nullptr;
        }

        g_created.fetch_add(1, std::memory_order_relaxed);
        return g_create.unsafe_call<void*>(parameters, value);
    }

    uint8_t* FindUnique(const char* name, const char* signature)
    {
        const module_info::Section& text = module_info::Text();
        const size_t matches = memory::CountMatches(text, signature);
        if (matches != 1)
        {
            logging::Error("effects: the {} signature matched {} times, expected 1", name, matches);
            return nullptr;
        }

        uint8_t* found = memory::Scan(text, signature);
        logging::Address(name, reinterpret_cast<uintptr_t>(found));
        return found;
    }

    bool InstallPoolGuard()
    {
        uint8_t* pool = FindUnique("effectPoolAllocate", kPoolSignature);
        uint8_t* create = FindUnique("effectCreate", kCreateSignature);
        if (!pool || !create)
            return false;

        // The first instruction carries a trailing immediate.
        g_poolInitialised = memory::ResolveRipRelative(pool + 2, pool + 7);
        g_poolSlots = memory::ResolveRipRelative(pool + 10);

        g_create = safetyhook::create_inline(create, reinterpret_cast<void*>(&CreateHook));
        if (!g_create)
        {
            logging::Error("effects: failed to hook effect creation");
            return false;
        }

        logging::Info("effects: new effects are declined with {} of {} index buffers left",
                      kReservedSlots, kPoolSlots);
        return true;
    }

    bool InstallDebrisGate()
    {
        const mgs4::frame_timing::Layout& timing = mgs4::frame_timing::Get();
        if (!timing.valid())
        {
            logging::Error("effects: the 60 Hz tick source is unavailable");
            return false;
        }

        uint8_t* burst = FindUnique("debrisBurst", kDebrisSignature);
        if (!burst)
            return false;

        const uint8_t* end = memory::ResolveRipRelative(burst + 9);
        if (end != memory::ResolveRipRelative(burst + 22))
        {
            logging::Error("effects: the debris burst's two exits disagree");
            return false;
        }

        g_frameTickDelta60 = timing.tickDelta60;
        g_debrisEnd = reinterpret_cast<uintptr_t>(end);
        g_debris = safetyhook::create_mid(burst, &DebrisHook);
        if (!g_debris)
        {
            logging::Error("effects: failed to hook the debris burst");
            return false;
        }

        logging::Info("effects: debris bursts gated to the native 60 Hz tick");
        return true;
    }
} // namespace

bool mgs4::InstallEffectFixes()
{
    const bool guarded = InstallPoolGuard();
    const bool gated = InstallDebrisGate();
    return guarded && gated;
}

void mgs4::LogEffectCounters(double intervalSeconds)
{
    static uint64_t lastCreated = 0, lastDeclined = 0, lastGated = 0;

    const uint64_t created = g_created.load(std::memory_order_relaxed);
    const uint64_t declined = g_declined.load(std::memory_order_relaxed);
    const uint64_t gated = g_burstsGated.load(std::memory_order_relaxed);
    if ((created == lastCreated && declined == lastDeclined && gated == lastGated) ||
        intervalSeconds <= 0.0)
        return;

    logging::Info("survey: effects created {:.0f}/s, declined {:.0f}/s, debris calls gated {:.0f}/s, "
                  "index buffers peaked at {} of {}",
                  static_cast<double>(created - lastCreated) / intervalSeconds,
                  static_cast<double>(declined - lastDeclined) / intervalSeconds,
                  static_cast<double>(gated - lastGated) / intervalSeconds,
                  g_peakUsed.load(std::memory_order_relaxed), kPoolSlots);
    lastCreated = created;
    lastDeclined = declined;
    lastGated = gated;
}
