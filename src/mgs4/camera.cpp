#include "mgs4/camera.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>

#include <safetyhook.hpp>

#include "core/codescan.h"
#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/frametiming.h"

// Camera timing.
//
// The player camera is stepped once per frame by a handful of small routines,
// and each goes wrong above 60 fps in its own way. They need four different
// corrections, which is why an earlier attempt that rescaled the camera
// update's whole effect by one factor was wrong in several places at once.
//
// Turning. Stick input drives a velocity per axis, and the velocity is added to
// the view angle every frame:
//
//     velocity = velocity * 0.7071 ^ (delta * 60) + stick * speed * (delta * 60)
//     angle   += (int) velocity
//
// The decay is framerate independent and the input is scaled by the frame
// time, which looks right, but the angle receives the velocity once per frame.
// The velocity settles at a per-frame value that shrinks far less than the
// frame does, so at 240 fps the camera turns about 3.5 times as fast. Scaling
// speed by (1 - 0.7071 ^ (delta * 60)) / (1 - 0.7071) makes the angle
// travelled per second, and the way it ramps up and down, match 60 fps
// exactly.
//
// That leaves the conversion to an integer angle. The fraction is discarded
// every frame, and at 240 fps a slow turn is a quarter of the per-frame value
// it is at 60, so a deflection that turns the camera gently at 60 truncates to
// nothing at all at 240. The fraction is now carried to the next frame.
//
// Look-around offset. In the modes that let the player look around while
// moving, the offset settles toward the stick by a fixed third per call:
//
//     offset += (stick * 5.859375 - offset) * (1/3)
//
// That is exponential smoothing with no frame time, so it converges four times
// sooner at 240. The framerate independent factor is 1 - (2/3) ^ (delta * 60).
// The 1/3 constant is shared with dozens of unrelated references, so the
// difference is applied to the operand at the two instructions that use it for
// each axis rather than to the constant.
//
// Lean. Pressing toward a wall or a duct side steps the offset toward a fixed
// target by at most 40 per call. The general case does the same thing with a
// limit of 40 * 60 * delta, so the engine already shows the right form; the
// lean routine simply lacks it. Its limit is scaled to match.
//
// Auto-follow. When the camera swings itself back behind the player, the yaw
// is nudged by a per-call amount with no frame time in it, so it swings back
// four times as fast. That step is scaled by the frame's share of a 60 Hz
// frame, with the same fraction carry as turning.
//
// The general look-around smoothing does not need the old blanket correction:
// the default mode limits its step by frame time already, and correcting it
// again made the camera slower than it should be.

namespace
{
    // The general camera update, holding the look-around smoothing.
    constexpr const char* kCameraUpdateSignature = "48 89 5C 24 10 56 48 83 EC 30 48 8B D9";

    // The lean step. Called from the camera update, and only acts in the
    // default camera mode while leaning.
    constexpr const char* kLeanStepSignature = "F6 81 30 01 00 00 20 48 8B D1 0F 57 C0";

    // The yaw and pitch velocity integrators. Identical apart from a stack slot.
    constexpr const char* kYawIntegratorSignature =
        "40 53 48 83 EC 20 48 8B D9 33 D2 B9 E0 00 00 00 E8 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? "
        "E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 0F BF 8B CA 00 00 00 48 6B C1 2C 48 8D 0D ?? ?? "
        "?? ?? F6 04 08 07 0F 85 ?? ?? ?? ?? 4C 8D 44 24 40";
    constexpr const char* kPitchIntegratorSignature =
        "40 53 48 83 EC 20 48 8B D9 33 D2 B9 E0 00 00 00 E8 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? "
        "E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 0F BF 8B CA 00 00 00 48 6B C1 2C 48 8D 0D ?? ?? "
        "?? ?? F6 04 08 07 0F 85 ?? ?? ?? ?? 4C 8D 44 24 38";

    // The auto-follow routine.
    constexpr const char* kFollowSignature = "40 53 48 83 EC 70 8B 05";

    // Inside the camera update: mulss xmm1,[stick scale] ; subss xmm1,xmm0 ;
    // mulss xmm1,[factor] ; addss xmm1,xmm0. The hook goes on the second
    // multiply, where xmm1 holds the distance still to cover.
    constexpr const char* kSmoothingStepPattern =
        "F3 0F 59 0D ?? ?? ?? ?? F3 0F 5C C8 F3 0F 59 0D ?? ?? ?? ?? F3 0F 58 C8";
    constexpr ptrdiff_t kSmoothingFactorInstruction = 12;
    constexpr size_t kSmoothingSites = 4;
    constexpr size_t kCameraUpdateWindow = 0x480;

    // Inside the lean step: the upper and lower limit loads.
    constexpr const char* kLeanUpperPattern = "F3 0F 10 0D";
    constexpr const char* kLeanLowerPattern = "F3 0F 10 1D";
    constexpr size_t kLeanWindow = 0xA8;

    // Inside each integrator: movss xmm0,[decay] ; call powf, the speed
    // multiply, and the truncation of velocity to the angle step followed by
    // the velocity store the hook goes on.
    constexpr const char* kDecayPattern = "F3 0F 10 05 ?? ?? ?? ?? E8";
    constexpr const char* kSpeedPattern = "F3 0F 59 93 ?? ?? 00 00";
    constexpr const char* kTruncatePattern = "F3 0F 2C C2 F3 0F 11 93 ?? ?? 00 00 66";
    constexpr ptrdiff_t kTruncateStoreInstruction = 4;
    constexpr size_t kIntegratorWindow = 0x160;

    // Inside the follow routine: mulss xmm0,[rbx+speed] ; cvttss2si eax,xmm0 ;
    // add [rbx+yaw],ax. The hook goes on the add.
    constexpr const char* kFollowStepPattern =
        "F3 0F 59 83 ?? ?? 00 00 F3 0F 2C C0 66 01 83 ?? ?? 00 00";
    constexpr ptrdiff_t kFollowAddInstruction = 12;
    constexpr size_t kFollowWindow = 0x140;

    constexpr ptrdiff_t kLookYawOffset = 0x194;

    constexpr float kReferenceFps = 60.0f;

    // Guards against a nonsensical frame delta, such as the first frame or a
    // stall while a level streams in.
    constexpr float kMaximumReasonableDelta = 0.2f;

    const float* g_frameDeltaSeconds = nullptr;

    // Resolved from the code at install time rather than written down.
    float g_smoothingFactor = 0.0f;
    float g_leanUpper = 0.0f;
    float g_leanLower = 0.0f;
    float g_turnDecay = 0.0f;
    ptrdiff_t g_speedOffset = 0;

    SafetyHookInline g_leanStep{};
    SafetyHookInline g_yawIntegrator{};
    SafetyHookInline g_pitchIntegrator{};
    std::array<SafetyHookMid, kSmoothingSites> g_smoothingHooks{};
    SafetyHookMid g_yawCarryHook{};
    SafetyHookMid g_pitchCarryHook{};
    SafetyHookMid g_followHook{};

    std::atomic<uint64_t> g_turnCalls{0};
    std::atomic<uint64_t> g_smoothingCalls{0};
    std::atomic<uint64_t> g_leanCalls{0};
    std::atomic<uint64_t> g_followCalls{0};

    // The frame's length as a share of a 60 Hz frame, when it is shorter than
    // one and the correction is wanted. Returns 1 when nothing should change.
    float FrameShare()
    {
        if (!g_frameDeltaSeconds || !config::Get().fixCameraTurnRate)
            return 1.0f;

        const float delta = *g_frameDeltaSeconds;
        if (!std::isfinite(delta) || delta <= 0.0f || delta > kMaximumReasonableDelta)
            return 1.0f;

        const float share = delta * kReferenceFps;
        return share < 1.0f ? share : 1.0f;
    }

    // The fraction of an integer angle step not yet applied, per camera and
    // axis. There are only ever a few cameras; an unknown one takes the oldest
    // slot, which costs it at most one frame's fraction.
    struct Carry
    {
        uintptr_t camera = 0;
        float value = 0.0f;
    };

    struct CarryTable
    {
        std::array<Carry, 4> slots{};
        size_t next = 0;

        float& For(uintptr_t camera)
        {
            for (Carry& slot : slots)
            {
                if (slot.camera == camera)
                    return slot.value;
            }

            Carry& slot = slots[next];
            next = (next + 1) % slots.size();
            slot.camera = camera;
            slot.value = 0.0f;
            return slot.value;
        }
    };

    CarryTable g_yawCarry{};
    CarryTable g_pitchCarry{};
    CarryTable g_followCarry{};

    // Emits the whole part of `amount` plus whatever was carried, and keeps the
    // rest for next time.
    int32_t TakeWhole(float& carry, float amount)
    {
        const float total = carry + amount;
        if (!std::isfinite(total))
        {
            carry = 0.0f;
            return static_cast<int32_t>(amount);
        }

        const auto whole = static_cast<int32_t>(total);
        carry = total - static_cast<float>(whole);
        return whole;
    }

    void SetEax(safetyhook::Context& ctx, int32_t value)
    {
        ctx.rax = static_cast<uintptr_t>(static_cast<uint32_t>(value));
    }

    // Look-around smoothing. xmm1 holds the distance left to cover and is about
    // to be multiplied by the stock factor.
    void SmoothingHook(safetyhook::Context& ctx)
    {
        g_smoothingCalls.fetch_add(1, std::memory_order_relaxed);

        const float share = FrameShare();
        if (share >= 1.0f)
            return;

        const float corrected = 1.0f - std::pow(1.0f - g_smoothingFactor, share);
        ctx.xmm1.f32[0] *= corrected / g_smoothingFactor;
    }

    // Turning. Runs the integrator with its speed scaled so the angle travelled
    // per second matches 60 fps; the original value is put back afterwards.
    void RunIntegrator(SafetyHookInline& hook, uint8_t* camera)
    {
        g_turnCalls.fetch_add(1, std::memory_order_relaxed);

        const float share = FrameShare();
        if (!camera || share >= 1.0f)
        {
            hook.unsafe_call(camera);
            return;
        }

        float& speed = *reinterpret_cast<float*>(camera + g_speedOffset);
        const float saved = speed;
        speed = saved * (1.0f - std::pow(g_turnDecay, share)) / (1.0f - g_turnDecay);
        hook.unsafe_call(camera);
        speed = saved;
    }

    void __fastcall YawIntegratorHook(uint8_t* camera)
    {
        RunIntegrator(g_yawIntegrator, camera);
    }

    void __fastcall PitchIntegratorHook(uint8_t* camera)
    {
        RunIntegrator(g_pitchIntegrator, camera);
    }

    // The integer conversion. eax holds the truncated step and xmm2 the
    // velocity it came from; rbx is the camera.
    void CarryAngle(CarryTable& table, safetyhook::Context& ctx)
    {
        float& carry = table.For(ctx.rbx);
        if (FrameShare() >= 1.0f)
        {
            carry = 0.0f;
            return;
        }

        SetEax(ctx, TakeWhole(carry, ctx.xmm2.f32[0]));
    }

    void YawCarryHook(safetyhook::Context& ctx)
    {
        CarryAngle(g_yawCarry, ctx);
    }

    void PitchCarryHook(safetyhook::Context& ctx)
    {
        CarryAngle(g_pitchCarry, ctx);
    }

    // Auto-follow. xmm0 holds the per-call yaw nudge and eax its truncation.
    void FollowHook(safetyhook::Context& ctx)
    {
        g_followCalls.fetch_add(1, std::memory_order_relaxed);

        float& carry = g_followCarry.For(ctx.rbx);
        const float share = FrameShare();
        if (share >= 1.0f)
        {
            carry = 0.0f;
            return;
        }

        SetEax(ctx, TakeWhole(carry, ctx.xmm0.f32[0] * share));
    }

    // Lean. The step is clamped per call by the stock limits; reclamp it to
    // the limits scaled by the frame's share, which is the form the engine
    // uses for the same step everywhere else.
    void __fastcall LeanStepHook(uint8_t* camera)
    {
        if (!camera)
        {
            g_leanStep.unsafe_call(camera);
            return;
        }

        float& yaw = *reinterpret_cast<float*>(camera + kLookYawOffset);
        const float before = yaw;
        g_leanStep.unsafe_call(camera);
        g_leanCalls.fetch_add(1, std::memory_order_relaxed);

        const float share = FrameShare();
        const float after = yaw;
        if (share >= 1.0f || !std::isfinite(before) || !std::isfinite(after))
            return;

        float step = after - before;
        const float upper = g_leanUpper * share;
        const float lower = g_leanLower * share;
        if (step > upper)
            step = upper;
        else if (step < lower)
            step = lower;

        yaw = before + step;
    }

    // Everything the camera hooks depend on, located and checked before
    // anything is installed. Either the whole set resolves or none of it is
    // used.
    struct Sites
    {
        std::array<uint8_t*, kSmoothingSites> smoothing{};
        uint8_t* lean = nullptr;
        uint8_t* yaw = nullptr;
        uint8_t* pitch = nullptr;
        uint8_t* yawCarry = nullptr;
        uint8_t* pitchCarry = nullptr;
        uint8_t* follow = nullptr;
    };

    bool ResolveSmoothing(Sites& sites)
    {
        uint8_t* update = codescan::FindUnique("camera", "cameraUpdate", kCameraUpdateSignature);
        if (!update)
            return false;

        if (codescan::CountIn(update, kCameraUpdateWindow, kSmoothingStepPattern) != kSmoothingSites)
        {
            logging::Error("camera: expected {} look-around smoothing steps in the camera update",
                           kSmoothingSites);
            return false;
        }

        const memory::Pattern pattern = memory::ParsePattern(kSmoothingStepPattern);
        float scale = 0.0f;
        for (size_t i = 0; i < kSmoothingSites; ++i)
        {
            uint8_t* site = memory::Scan(std::span<uint8_t>(update, kCameraUpdateWindow), pattern, i);
            const float siteScale = codescan::ReadRipFloat(site + 4, site + 8);
            const float siteFactor = codescan::ReadRipFloat(site + 16, site + 20);

            // Every site must use the same stick scale and the same factor, and
            // the factor must be a real smoothing fraction.
            if (i == 0)
            {
                scale = siteScale;
                g_smoothingFactor = siteFactor;
            }
            if (siteScale != scale || siteFactor != g_smoothingFactor || !(siteFactor > 0.0f) ||
                !(siteFactor < 1.0f))
            {
                logging::Error("camera: smoothing step {} does not match the others", i);
                return false;
            }

            sites.smoothing[i] = site + kSmoothingFactorInstruction;
        }

        logging::Info("camera: look-around smoothing scale {}, factor {}", scale, g_smoothingFactor);
        return true;
    }

    bool ResolveLean(Sites& sites)
    {
        sites.lean = codescan::FindUnique("camera", "leanStep", kLeanStepSignature);
        if (!sites.lean)
            return false;

        uint8_t* upper = codescan::FindOnceIn(sites.lean, kLeanWindow, kLeanUpperPattern);
        uint8_t* lower = codescan::FindOnceIn(sites.lean, kLeanWindow, kLeanLowerPattern);
        if (!upper || !lower)
        {
            logging::Error("camera: the lean step's limits were not found");
            return false;
        }

        // The hook reads and rewrites the look-around yaw, so the routine has to
        // be the one storing to it: movss [rdx + offset], xmm2.
        if (codescan::CountIn(sites.lean, kLeanWindow, "F3 0F 11 92 94 01 00 00") != 1)
        {
            logging::Error("camera: the lean step does not store the look-around yaw at +{:#x}",
                           kLookYawOffset);
            return false;
        }

        g_leanUpper = codescan::ReadRipFloat(upper + 4, upper + 8);
        g_leanLower = codescan::ReadRipFloat(lower + 4, lower + 8);
        if (!(g_leanUpper > 0.0f) || !(g_leanLower < 0.0f))
        {
            logging::Error("camera: implausible lean limits {} and {}", g_leanLower, g_leanUpper);
            return false;
        }

        logging::Info("camera: lean step limited to [{}, {}] per call", g_leanLower, g_leanUpper);
        return true;
    }

    bool ResolveIntegrator(const char* name, const char* signature, uint8_t*& function,
                           uint8_t*& carrySite)
    {
        function = codescan::FindUnique("camera", name, signature);
        if (!function)
            return false;

        uint8_t* decay = codescan::FindOnceIn(function, kIntegratorWindow, kDecayPattern);
        uint8_t* speed = codescan::FindOnceIn(function, kIntegratorWindow, kSpeedPattern);
        uint8_t* truncate = codescan::FindOnceIn(function, kIntegratorWindow, kTruncatePattern);
        if (!decay || !speed || !truncate)
        {
            logging::Error("camera: the {} body does not have the expected shape", name);
            return false;
        }

        const float decayValue = codescan::ReadRipFloat(decay + 4, decay + 8);
        int32_t speedOffset = 0;
        std::memcpy(&speedOffset, speed + 4, sizeof(speedOffset));

        if (!(decayValue > 0.0f) || !(decayValue < 1.0f))
        {
            logging::Error("camera: implausible {} decay {}", name, decayValue);
            return false;
        }

        // Both integrators have to agree, or one of them is not what it seems.
        if (g_turnDecay != 0.0f && (decayValue != g_turnDecay || speedOffset != g_speedOffset))
        {
            logging::Error("camera: the yaw and pitch integrators disagree");
            return false;
        }

        g_turnDecay = decayValue;
        g_speedOffset = speedOffset;
        carrySite = truncate + kTruncateStoreInstruction;
        return true;
    }

    bool ResolveFollow(Sites& sites)
    {
        uint8_t* follow = codescan::FindUnique("camera", "followYaw", kFollowSignature);
        if (!follow)
            return false;

        uint8_t* step = codescan::FindOnceIn(follow, kFollowWindow, kFollowStepPattern);
        if (!step)
        {
            logging::Error("camera: the auto-follow step was not found");
            return false;
        }

        int32_t speedOffset = 0;
        std::memcpy(&speedOffset, step + 4, sizeof(speedOffset));
        if (speedOffset != g_speedOffset)
        {
            logging::Error("camera: the auto-follow speed field disagrees with turning");
            return false;
        }

        sites.follow = step + kFollowAddInstruction;
        return true;
    }
} // namespace

bool mgs4::InstallCameraTiming()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid())
    {
        logging::Error("camera: the frame timing struct is unavailable");
        return false;
    }

    Sites sites{};
    if (!ResolveSmoothing(sites) || !ResolveLean(sites) ||
        !ResolveIntegrator("yawIntegrator", kYawIntegratorSignature, sites.yaw, sites.yawCarry) ||
        !ResolveIntegrator("pitchIntegrator", kPitchIntegratorSignature, sites.pitch,
                           sites.pitchCarry) ||
        !ResolveFollow(sites))
    {
        logging::Error("camera: not every camera site resolved, installing none of them");
        return false;
    }

    logging::Info("camera: turn decay {} per 60 Hz frame, speed at +{:#x}", g_turnDecay,
                  g_speedOffset);

    g_frameDeltaSeconds = timing.frameDeltaSeconds;

    for (size_t i = 0; i < kSmoothingSites; ++i)
        g_smoothingHooks[i] = safetyhook::create_mid(sites.smoothing[i], &SmoothingHook);
    g_leanStep = safetyhook::create_inline(sites.lean, reinterpret_cast<void*>(&LeanStepHook));
    g_yawIntegrator = safetyhook::create_inline(sites.yaw, reinterpret_cast<void*>(&YawIntegratorHook));
    g_pitchIntegrator =
        safetyhook::create_inline(sites.pitch, reinterpret_cast<void*>(&PitchIntegratorHook));
    g_yawCarryHook = safetyhook::create_mid(sites.yawCarry, &YawCarryHook);
    g_pitchCarryHook = safetyhook::create_mid(sites.pitchCarry, &PitchCarryHook);
    g_followHook = safetyhook::create_mid(sites.follow, &FollowHook);

    bool ok = g_leanStep && g_yawIntegrator && g_pitchIntegrator && g_yawCarryHook &&
              g_pitchCarryHook && g_followHook;
    for (const SafetyHookMid& hook : g_smoothingHooks)
        ok = ok && static_cast<bool>(hook);

    if (!ok)
    {
        // Partial installation would leave, for example, the speed scaled with
        // no fraction carry. Take everything back out instead.
        logging::Error("camera: a hook failed to install, removing all camera hooks");
        g_smoothingHooks = {};
        g_leanStep = {};
        g_yawIntegrator = {};
        g_pitchIntegrator = {};
        g_yawCarryHook = {};
        g_pitchCarryHook = {};
        g_followHook = {};
        g_frameDeltaSeconds = nullptr;
        return false;
    }

    logging::Info("camera: turning, look-around, lean and auto-follow normalised to 60 Hz");
    return true;
}

void mgs4::LogCameraCounters(double intervalSeconds)
{
    static uint64_t lastTurn = 0, lastSmoothing = 0, lastLean = 0, lastFollow = 0;

    const uint64_t turn = g_turnCalls.load(std::memory_order_relaxed);
    const uint64_t smoothing = g_smoothingCalls.load(std::memory_order_relaxed);
    const uint64_t lean = g_leanCalls.load(std::memory_order_relaxed);
    const uint64_t follow = g_followCalls.load(std::memory_order_relaxed);
    if (turn == 0 && smoothing == 0 && lean == 0 && follow == 0)
        return;

    const auto rate = [intervalSeconds](uint64_t now, uint64_t& last) {
        const double per =
            intervalSeconds > 0.0 ? static_cast<double>(now - last) / intervalSeconds : 0.0;
        last = now;
        return per;
    };

    logging::Info("survey: camera turning {:.0f}/s, look-around {:.0f}/s, lean {:.0f}/s, "
                  "auto-follow {:.0f}/s",
                  rate(turn, lastTurn), rate(smoothing, lastSmoothing), rate(lean, lastLean),
                  rate(follow, lastFollow));
}
