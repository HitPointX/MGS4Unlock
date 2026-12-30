#include "mgs4/physics.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

#include <safetyhook.hpp>

#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"

// Rigid-body physics timing.
//
// The engine steps the physics world with the frame time. That is the correct
// shape for an integrator whose error scales with step size, and the wrong one
// for a constraint solver, which is what this is. Halving the step does not
// halve the error: it changes how far the solver gets through its constraint
// iterations per unit of simulated time, so a chain of small linked bodies
// that settles at 1/60 will not settle at 1/240. It reads as jitter, and the
// lighter and more linked the object, the worse it looks.
//
// This is why the fix is an accumulator rather than a scale factor. There is no
// multiplier that makes an undersized step behave like a correctly sized one:
// the step has to actually be the size the solver was tuned for. Real time is
// banked and released in whole multiples of the world's own fixed step, so at
// 240 fps three frames in four advance the world not at all and the fourth
// advances it exactly one step.
//
// The burst is clamped so a stall cannot hand the solver a large multiple of
// its step and blow it up. Time beyond the clamp is dropped rather than carried,
// on the grounds that after a hitch the right thing is to resume, not to
// fast-forward through the backlog.

namespace
{
    constexpr const char* kPhysicsWorldTimeStepSignature =
        "48 89 5C 24 10 57 48 83 EC 60 8B 41 08 45 33 C9";

    // The world's own tuned step, carried in the world object.
    constexpr ptrdiff_t kFixedStepOffset = 0x670;

    // Most steps to release in one call. Two absorbs ordinary jitter without
    // letting a stall turn into a burst the solver cannot take.
    constexpr uint32_t kMaximumBurst = 2;

    // A step outside this range is not a tuned timestep and is left alone.
    constexpr float kMinimumPlausibleStep = 1.0f / 1000.0f;
    constexpr float kMaximumPlausibleStep = 1.0f;

    SafetyHookInline g_physicsWorldTimeStep{};

    // More than one physics world can exist, and each keeps its own time. Keyed
    // by world pointer, small and fixed: there are only ever a handful.
    struct WorldTime
    {
        uintptr_t world = 0;
        float fixedStep = 0.0f;
        double accumulator = 0.0;
    };

    // Banked time is compared against whole steps after repeated float to
    // double round trips, so a frame that has banked exactly one step can come
    // out as 0.99999 of one. Without a tolerance that frame is deferred and the
    // step lands a frame late, which reads as a periodic hitch.
    constexpr double kStepTolerance = 1e-5;

    // A frame at least this fraction of the world's step is treated as being
    // at its native rate. Wide enough to absorb VRR jitter around 60 fps.
    constexpr float kPassThroughFraction = 0.95f;

    constexpr size_t kMaxWorlds = 8;
    WorldTime g_worlds[kMaxWorlds];
    std::mutex g_worldsMutex;

    std::atomic<uint64_t> g_calls{0};
    std::atomic<uint64_t> g_deferred{0};
    std::atomic<uint64_t> g_stepped{0};
    std::atomic<uint32_t> g_reportedStep{0};

    // Returns the accumulator for a world, claiming a slot if it is new. Under
    // the lock: called a few hundred times a second at most, and correctness
    // matters more than the contention. A world whose step has changed is
    // treated as new: time banked against the old step means nothing against
    // the new one.
    double* AccumulatorFor(uintptr_t world, float fixedStep)
    {
        for (auto& slot : g_worlds)
        {
            if (slot.world == world)
            {
                if (slot.fixedStep != fixedStep)
                {
                    slot.fixedStep = fixedStep;
                    slot.accumulator = 0.0;
                }
                return &slot.accumulator;
            }
            if (slot.world == 0)
            {
                slot.world = world;
                slot.fixedStep = fixedStep;
                slot.accumulator = 0.0;
                return &slot.accumulator;
            }
        }
        return nullptr;
    }

    void __fastcall PhysicsWorldTimeStepHook(uint8_t* world, float deltaTime)
    {
        g_calls.fetch_add(1, std::memory_order_relaxed);

        if (config::Get().freezeSolver == config::Settings::Solver::Physics)
            return;

        if (!world || !config::Get().fixPhysicsTiming || !std::isfinite(deltaTime) ||
            deltaTime <= 0.0f)
        {
            g_physicsWorldTimeStep.unsafe_call(world, deltaTime);
            return;
        }

        const float fixedStep = *reinterpret_cast<const float*>(world + kFixedStepOffset);
        if (!std::isfinite(fixedStep) || fixedStep < kMinimumPlausibleStep ||
            fixedStep > kMaximumPlausibleStep)
        {
            // Not a world we understand. Leave it exactly as it was.
            g_physicsWorldTimeStep.unsafe_call(world, deltaTime);
            return;
        }

        // Logged once so the offset can be sanity-checked against a real value
        // rather than trusted.
        uint32_t expected = 0;
        uint32_t asBits = 0;
        std::memcpy(&asBits, &fixedStep, sizeof(asBits));
        if (g_reportedStep.compare_exchange_strong(expected, asBits, std::memory_order_relaxed))
            logging::Info("physics: the world's fixed step reads {:.6f}", fixedStep);

        // At or below the world's own rate there is nothing to correct, and an
        // accumulator would only add hitches stock never had: 59.94 Hz frames
        // against a 60 Hz step bank a little short every frame and eventually
        // drop one. Hand such frames through untouched and forget any banked
        // time, so the engine behaves exactly as shipped below its tuned rate.
        if (deltaTime >= fixedStep * kPassThroughFraction)
        {
            {
                std::lock_guard<std::mutex> guard(g_worldsMutex);
                if (double* accumulator =
                        AccumulatorFor(reinterpret_cast<uintptr_t>(world), fixedStep))
                    *accumulator = 0.0;
            }
            g_physicsWorldTimeStep.unsafe_call(world, deltaTime);
            return;
        }

        float release = 0.0f;
        {
            std::lock_guard<std::mutex> guard(g_worldsMutex);

            double* accumulator =
                AccumulatorFor(reinterpret_cast<uintptr_t>(world), fixedStep);
            if (!accumulator)
            {
                // More worlds than slots. Stepping it unchanged is wrong but
                // predictable, which beats silently freezing it.
                g_physicsWorldTimeStep.unsafe_call(world, deltaTime);
                return;
            }

            *accumulator += static_cast<double>(deltaTime);

            uint32_t steps = static_cast<uint32_t>(
                *accumulator / static_cast<double>(fixedStep) + kStepTolerance);
            if (steps == 0)
            {
                // Less than one step banked. The world does not move this frame.
                g_deferred.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            if (steps > kMaximumBurst)
            {
                steps = kMaximumBurst;
                *accumulator = 0.0;
                release = static_cast<float>(steps) * fixedStep;
            }
            else
            {
                release = static_cast<float>(steps) * fixedStep;
                *accumulator -= static_cast<double>(release);
                if (*accumulator < 0.0)
                    *accumulator = 0.0;
            }
        }

        g_stepped.fetch_add(1, std::memory_order_relaxed);
        g_physicsWorldTimeStep.unsafe_call(world, release);
    }
} // namespace

bool mgs4::InstallPhysicsTiming()
{
    const module_info::Section& text = module_info::Text();
    const size_t matches = memory::CountMatches(text, kPhysicsWorldTimeStepSignature);
    if (matches != 1)
    {
        logging::Error("physics: the world time step signature matched {} times, expected 1",
                       matches);
        return false;
    }

    uint8_t* step = memory::Scan(text, kPhysicsWorldTimeStepSignature);
    logging::Address("physicsWorldTimeStep", reinterpret_cast<uintptr_t>(step));

    g_physicsWorldTimeStep =
        safetyhook::create_inline(step, reinterpret_cast<void*>(&PhysicsWorldTimeStepHook));
    if (!g_physicsWorldTimeStep)
    {
        logging::Error("physics: failed to hook the world time step");
        return false;
    }

    logging::Info("physics: rigid bodies held to the world's own fixed step");
    return true;
}

void mgs4::LogPhysicsCounters(double intervalSeconds)
{
    static uint64_t lastCalls = 0, lastDeferred = 0, lastStepped = 0;

    const uint64_t calls = g_calls.load(std::memory_order_relaxed);
    if (calls == 0)
        return;

    const auto rate = [intervalSeconds](uint64_t now, uint64_t& last) {
        const double per =
            intervalSeconds > 0.0 ? static_cast<double>(now - last) / intervalSeconds : 0.0;
        last = now;
        return per;
    };

    logging::Info("survey: physics {:.0f}/s ({:.0f}/s stepped, {:.0f}/s deferred)",
                  rate(calls, lastCalls), rate(g_stepped.load(std::memory_order_relaxed), lastStepped),
                  rate(g_deferred.load(std::memory_order_relaxed), lastDeferred));
}
