#include "mgs4/cloth.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>

#include <safetyhook.hpp>

#include "core/codescan.h"
#include "core/config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/frametiming.h"
#include "mgs4/motiontrace.h"
#include "mgs4/timing.h"

// Cloth timing.
//
// Earlier attempts here gated the cloth producer on the engine's 60 Hz tick and
// nothing else. That fixed the sway rate but consistently produced a doubled,
// semi-transparent cloth, through several variations of what the skipped frame
// did. The reason is structural rather than a detail of the skip: cloth is not
// timed in isolation.
//
// The engine funnels simulation timing through one function, called here the
// task timing function. It reads the real frame delta, multiplies by 59.94 to
// express the frame in 60 Hz ticks, and splits that into a whole substep count
// plus a remainder, handing the caller both a step size and a step count. Every
// simulation task asks it how much time this frame is worth.
//
// Gating the cloth producer while leaving that function alone puts cloth and
// everything feeding it on different clocks: the producer runs at 60 Hz while
// the rest of the pipeline advances at the full frame rate. Two parts of the
// same garment then disagree about what time it is, which is what showed up on
// screen as two overlapping layers.
//
// So the fix is a set rather than a single hook:
//
//   * The task timing function substitutes the exact frame delta for a task
//     whose stock step would over-advance it, so simulation advances by real
//     time rather than by a step sized for 60 Hz.
//   * Cloth goes through that same substitution and is simulated every frame.
//     The obvious alternative -- keep cloth's native fixed step and run the
//     solver only on 60 Hz frames -- was tried first and at length. It fixes
//     the rate, but every variation of it left a doubled, semi-transparent
//     copy of the garment on screen, because a garment whose solver only runs
//     on some frames ends up inconsistent with the parts of the pipeline that
//     run on all of them. Simulating every frame has none of that. The stiff
//     solver copes with the shorter step better than the mismatch.
//   * A per-thread flag around the cloth entry points still marks cloth work,
//     so the gated mode remains available for comparison. It is per-thread
//     because the timing function is shared and cloth runs on job threads.
//
// The flags have to be per-thread, not global: this timing function is called
// from the engine's job threads, so a global would let one thread's cloth work
// change the timing another thread sees.

namespace
{
    constexpr const char* kSpursTaskTimingSignature =
        "48 89 5C 24 08 57 48 83 EC 40 8B 05 ?? ?? ?? ?? 48 8B D9 0B 05 ?? ?? ?? ?? "
        "0F 29 74 24 30 0F 29 7C 24 20 8B FA";

    constexpr const char* kClothManagerUpdateSignature =
        "48 89 74 24 10 57 48 83 EC 30 48 8B 81 80 03 00 00 41 8B F0 0F 29 74 24 20 "
        "48 8B F9 0F 28 F1 83 38 00";

    constexpr const char* kClothProducerUpdateSignature =
        "48 89 5C 24 18 55 57 41 56 48 81 EC 10 01 00 00 48 8B B9 70 03 00 00 "
        "45 33 F6 41 8B E8 48 8B D9";

    // The transform publish entry point, called on frames where the solver is
    // skipped so the renderer still gets a transform rather than nothing.
    constexpr const char* kClothTransformPublishSignature =
        "48 8B 41 08 4C 8B D1 83 38 00 C7 40 04 00 00 00 00 74 ?? 49 8B 42 08 "
        "4C 63 40 04 44 3B 00";

    // Snake's bandana runs through a separate hair solver, and it does not want
    // the real frame delta the way the rest of the simulation does. Fed a much
    // shorter step it floats up off his head instead of draping: gravity is
    // integrated per step and so scales down with the step, while the chain
    // constraints keep their stiffness, so the chain never settles.
    //
    // Giving it a fixed step near 1/60 regardless of framerate keeps the solve
    // in the regime it was tuned for. The step is the engine's own reference
    // value rather than a round 1/60.
    constexpr const char* kHairSimulationUpdateSignature =
        "40 53 48 81 EC D0 00 00 00 48 8B D9 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? "
        "48 8B 81 48 02 00 00 48 85 C0";

    constexpr float kSixtyHertzStep = 0.016683351f; // 1/59.94, one 60 Hz tick
    constexpr ptrdiff_t kHairChainCountOffset = 0x260;

    // The direct cloth solver's owner. Each frame it refreshes the garment's
    // transforms, asks the task timing for a step (with no substep limit, so
    // it gets the stock path: a fixed 1/59.94 step and a count of 60 Hz ticks
    // rounded up, never fewer than one), flips the garment's particle buffer
    // pair, and runs the solver. A set flag in the owner skips everything from
    // the timing call on. The solver itself ends by publishing bones from the
    // current particle buffer and copying the garment's transform into the
    // slot the renderer draws from.
    //
    // At 240 fps that one-tick minimum hands the solver a full 60 Hz step on
    // every frame, so the garment moves at four times its speed. It is not
    // reached by the cloth scope, so nothing corrected it.
    constexpr const char* kDirectClothOwnerSignature =
        "48 89 5C 24 08 57 48 81 EC B0 00 00 00 48 8B D9 0F 29 B4 24 A0 00 00 00 "
        "48 8B 89 A8 00 00 00 48 85 C9";
    constexpr size_t kDirectClothOwnerWindow = 0x230;

    // The solver, as hooked for diagnostics in timing.cpp.
    constexpr const char* kDirectClothSolverSignature =
        "48 8B C4 55 53 48 8D A8 78 FE FF FF 48 81 EC 78 02 00 00 4C 8B 89 58 04 00 00 "
        "48 8B D9";
    constexpr size_t kDirectClothSolverWindow = 0x500;

    // In the owner: the garment pointer, the skip flag and the buffer index.
    constexpr const char* kOwnerClothLoad = "48 8B 8B 90 00 00 00";
    constexpr const char* kOwnerSkipTest = "39 BB C4 00 00 00";
    constexpr const char* kOwnerBufferFlip = "83 B3 C0 00 00 00 01";
    constexpr ptrdiff_t kOwnerClothOffset = 0x90;
    constexpr ptrdiff_t kOwnerSkipOffset = 0xC4;
    constexpr ptrdiff_t kOwnerBufferIndexOffset = 0xC0;

    // In the solver: the buffer pair, the bone publish and the transform copy.
    constexpr const char* kSolverBufferLoad = "4A 8B 44 C1 08";
    constexpr const char* kSolverPublishTail =
        "48 8B D7 48 8B CB E8 ?? ?? ?? ?? 48 8B 83 ?? ?? 00 00 44 0F 28";
    constexpr const char* kSolverTransformStore = "66 0F 7F 83 ?? ?? 00 00";
    constexpr ptrdiff_t kClothBufferTableOffset = 0x08;
    constexpr size_t kTransformBytes = 0x40;

    using DirectClothOwnerFn = void(__fastcall*)(uint8_t*);
    using BonePublishFn = void(__fastcall*)(uint8_t* cloth, uint8_t** particleBuffer);

    SafetyHookInline g_directClothOwner{};
    BonePublishFn g_bonePublish = nullptr;
    ptrdiff_t g_transformSourceOffset = 0;
    ptrdiff_t g_transformDestOffset = 0;

    // A second owner of the same shape as the direct cloth owner, driving a
    // different solver (Naomi's hair in the helicopter, among others). It
    // asks the task timing for a step with no limit and gets a whole tick
    // every frame, four times too fast at 240. Given the real frame time as a
    // single step it moves at the right speed. FreezeSolver = othercloth
    // skips it, for diagnosis.
    constexpr const char* kOtherClothOwnerSignature =
        "48 89 5C 24 08 57 48 81 EC A0 00 00 00 48 8B 81 98 00 00 00 48 8B D9";
    SafetyHookInline g_otherClothOwner{};
    std::atomic<uint64_t> g_otherClothCalls{0};

    bool IsNativeTick();

    thread_local bool t_inOtherClothOwner = false;
    SafetyHookInline g_otherClothSolver{};


    // The engine's "how long is this frame's step" helper: the task timing
    // with no step limit, returned as step times count. Above 60 fps that is a
    // whole 1/60 every frame. Hooked to see who uses it and to probe one
    // caller (ProbeTaskCaller) with the real frame time.
    constexpr const char* kStepSecondsSignature =
        "48 83 EC 28 33 D2 48 8D 4C 24 30 E8 ?? ?? ?? ?? 0F 57 C0 8B C8 F3 48 0F 2A C1 "
        "F3 0F 59 44 24 30 48 83 C4 28 C3";
    SafetyHookInline g_stepSeconds{};
    const float* g_frameDeltaSeconds = nullptr;
    thread_local bool t_inStepSeconds = false;

    void RecordCaller(uintptr_t rva, uint32_t maxSteps);

    float __fastcall StepSecondsHook()
    {
        const uintptr_t caller =
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - module_info::Base();
        RecordCaller(caller, 0xFFFF);

        t_inStepSeconds = true;
        const float seconds = g_stepSeconds.unsafe_call<float>();
        t_inStepSeconds = false;

        const uintptr_t probe = config::Get().probeTaskCaller;
        if (probe != 0 && caller == probe)
        {
            const float exactDelta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
            if (exactDelta > 0.0f && std::isfinite(exactDelta) && exactDelta < seconds)
                return exactDelta;
        }
        return seconds;
    }

    std::atomic<uint64_t> g_directCalls{0};
    std::atomic<uint64_t> g_directHeld{0};

    // Strip cloth pose hold.
    //
    // A strip solver drives the tips of a chain of bones: hair strands, straps,
    // dangling gear. Every frame the character's animation writes its rest pose
    // into the bone palette, and on a frame where the solver runs it overwrites
    // each tip with the simulated pose. Gated to 60 Hz, the solver does not run
    // on the frames in between, so those frames show the rest pose and the
    // accessory alternates between two shapes several times per 60 Hz tick,
    // which reads as flicker or a semi-transparent double.
    //
    // So each solve's result is kept, with the anchor bone it was solved
    // against, and on the frames in between each tip that the animation reset
    // is given its last simulated pose again, carried along by however far its
    // anchor has moved since. A tip is only written if it still holds exactly
    // the rest pose the animation would give it; anything else means another
    // writer owns it this frame, and it is left alone.
    //
    // Solves are captured where they complete: after the producer returns, or
    // for a producer that hands its solve to a worker job, after that worker
    // returns. The worker is shared with other systems, so it only captures for
    // a producer the producer hook registered as waiting on a solve.
    constexpr const char* kStripWorkerSignature =
        "48 8B C4 55 41 54 48 8D A8 58 FC FF FF 48 81 EC 98 04 00 00";

    // The worker loads each solver's palette for its tip writer:
    // mov rdx, [r11 + palette].
    constexpr const char* kWorkerPaletteLoad = "49 8B 93 90 01 00 00";
    constexpr size_t kStripWorkerWindow = 0x800;

    constexpr ptrdiff_t kProducerObjectList = 0x08;
    constexpr ptrdiff_t kObjectListArray = 0x10;
    constexpr ptrdiff_t kSolverProducer = 0x240;
    constexpr ptrdiff_t kSolverJointCount = 0x188;
    constexpr ptrdiff_t kSolverPalette = 0x190;
    constexpr ptrdiff_t kSolverBindingCount = 0x1C8;
    constexpr ptrdiff_t kSolverBindings = 0x1D0;
    constexpr ptrdiff_t kWorkerContextHost = 0x18;

    // Nonzero when the producer hands its solve to a worker job rather than
    // solving in place; the producer update tests this byte to choose.
    constexpr ptrdiff_t kProducerQueuedFlag = 0x18;
    constexpr ptrdiff_t kProducerHostOffset = 0x30;
    constexpr int32_t kMaximumObjects = 256;
    constexpr int32_t kMaximumBindings = 512;
    constexpr int32_t kMaximumJoints = 0x8000;

    // A captured solve older than this is not replayed. A gated solver runs
    // every 60 Hz tick, so anything this old belongs to a scene that moved on.
    constexpr uint64_t kPoseFreshMs = 200;

    // Bone matrices are row-vector affine transforms: rows 0 to 2 are the
    // basis and row 3 the translation.
    struct Matrix
    {
        float m[16];
    };

    struct StripBinding
    {
        int16_t anchor;
        int16_t secondary;
        int16_t tip;
        int16_t points[2];
        int16_t unused[3];
    };
    static_assert(sizeof(StripBinding) == 16);

    struct TipPose
    {
        int16_t anchor = -1;
        int16_t tip = -1;
        Matrix anchorAtSolve{};
        Matrix rest{};
        Matrix solved{};
        bool captured = false;
    };

    struct SolverPose
    {
        const uint8_t* producer = nullptr;
        Matrix* palette = nullptr;
        const StripBinding* bindings = nullptr;
        int32_t bindingCount = 0;
        int32_t jointCount = 0;
        bool pending = false;
        uint64_t capturedAt = 0;
        std::vector<TipPose> tips;
    };

    std::mutex g_poseMutex;
    std::unordered_map<const uint8_t*, SolverPose> g_poses;
    std::unordered_map<const uint8_t*, uint64_t> g_pendingProducers;
    SafetyHookInline g_stripWorker{};

    std::atomic<uint64_t> g_tipsRestored{0};
    std::atomic<uint64_t> g_solvesCaptured{0};

    struct SolverView
    {
        Matrix* palette = nullptr;
        const StripBinding* bindings = nullptr;
        int32_t bindingCount = 0;
        int32_t jointCount = 0;
    };

    bool ReadSolver(const uint8_t* producer, const uint8_t* solver, SolverView& view)
    {
        if (!solver || *reinterpret_cast<const uint8_t* const*>(solver + kSolverProducer) != producer)
            return false;

        view.palette = *reinterpret_cast<Matrix* const*>(solver + kSolverPalette);
        view.bindings = *reinterpret_cast<const StripBinding* const*>(solver + kSolverBindings);
        view.bindingCount = *reinterpret_cast<const int32_t*>(solver + kSolverBindingCount);
        view.jointCount = *reinterpret_cast<const int32_t*>(solver + kSolverJointCount);
        return view.palette && view.bindings && view.bindingCount > 0 &&
               view.bindingCount <= kMaximumBindings && view.jointCount > 0 &&
               view.jointCount <= kMaximumJoints;
    }

    template <typename Fn>
    void ForEachSolver(const uint8_t* producer, Fn&& fn)
    {
        const uint8_t* list = *reinterpret_cast<const uint8_t* const*>(producer + kProducerObjectList);
        if (!list)
            return;

        const int32_t count = *reinterpret_cast<const int32_t*>(list);
        uint8_t* const* objects = *reinterpret_cast<uint8_t* const* const*>(list + kObjectListArray);
        if (count <= 0 || count > kMaximumObjects || !objects)
            return;

        for (int32_t i = 0; i < count; ++i)
        {
            SolverView view{};
            if (ReadSolver(producer, objects[i], view))
                fn(objects[i], view);
        }
    }

    bool Finite(const Matrix& matrix)
    {
        for (float value : matrix.m)
        {
            if (!std::isfinite(value))
                return false;
        }
        return true;
    }

    bool SameMatrix(const Matrix& a, const Matrix& b)
    {
        return std::memcmp(&a, &b, sizeof(Matrix)) == 0;
    }

    bool NearMatrix(const Matrix& a, const Matrix& b)
    {
        for (int i = 0; i < 16; ++i)
        {
            const double tolerance = 1e-4 + 1e-5 * std::fabs(static_cast<double>(b.m[i]));
            if (!(std::fabs(static_cast<double>(a.m[i]) - b.m[i]) <= tolerance))
                return false;
        }
        return true;
    }

    // Expresses `pose` relative to the anchor it was taken against, then puts
    // it back relative to where that anchor is now.
    bool Carry(const Matrix& pose, const Matrix& from, const Matrix& to, Matrix& out)
    {
        if (SameMatrix(from, to))
        {
            out = pose;
            return true;
        }

        // Inverse of the anchor's 3x3 basis, by cofactors.
        const auto f = [&from](int row, int column) {
            return static_cast<double>(from.m[row * 4 + column]);
        };
        double inverse[3][3];
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                const int r1 = (c + 1) % 3, r2 = (c + 2) % 3;
                const int c1 = (r + 1) % 3, c2 = (r + 2) % 3;
                inverse[r][c] = f(r1, c1) * f(r2, c2) - f(r1, c2) * f(r2, c1);
            }
        }
        const double determinant =
            f(0, 0) * inverse[0][0] + f(0, 1) * inverse[1][0] + f(0, 2) * inverse[2][0];
        if (!std::isfinite(determinant) || std::fabs(determinant) < 1e-12)
            return false;

        for (int row = 0; row < 4; ++row)
        {
            double vector[3];
            for (int c = 0; c < 3; ++c)
            {
                vector[c] = pose.m[row * 4 + c];
                if (row == 3)
                    vector[c] -= from.m[12 + c];
            }

            double local[3];
            for (int c = 0; c < 3; ++c)
            {
                local[c] = (vector[0] * inverse[0][c] + vector[1] * inverse[1][c] +
                            vector[2] * inverse[2][c]) /
                           determinant;
            }

            for (int c = 0; c < 3; ++c)
            {
                double value = local[0] * to.m[c] + local[1] * to.m[4 + c] + local[2] * to.m[8 + c];
                if (row == 3)
                    value += to.m[12 + c];
                out.m[row * 4 + c] = static_cast<float>(value);
            }
            out.m[row * 4 + 3] = pose.m[row * 4 + 3];
        }
        return Finite(out);
    }

    // Before a gated solve: note each tip's rest pose and its anchor.
    void BeginStripSolve(const uint8_t* producer)
    {
        std::lock_guard<std::mutex> guard(g_poseMutex);
        g_pendingProducers[producer] = ::GetTickCount64();

        ForEachSolver(producer, [producer](const uint8_t* solver, const SolverView& view) {
            SolverPose& pose = g_poses[solver];
            pose.producer = producer;
            pose.palette = view.palette;
            pose.bindings = view.bindings;
            pose.bindingCount = view.bindingCount;
            pose.jointCount = view.jointCount;
            pose.pending = true;
            pose.tips.assign(static_cast<size_t>(view.bindingCount), TipPose{});

            for (int32_t i = 0; i < view.bindingCount; ++i)
            {
                const StripBinding& binding = view.bindings[i];
                if (binding.anchor < 0 || binding.anchor >= view.jointCount || binding.tip < 0 ||
                    binding.tip >= view.jointCount || binding.anchor == binding.tip)
                    continue;

                TipPose& tip = pose.tips[static_cast<size_t>(i)];
                tip.anchor = binding.anchor;
                tip.tip = binding.tip;
                tip.anchorAtSolve = view.palette[binding.anchor];
                tip.rest = view.palette[binding.tip];
            }
        });
    }

    // After a solve has landed: keep each tip the solver moved. Returns false
    // if nothing has moved yet, meaning the solve is still in flight.
    bool CompleteStripSolve(const uint8_t* producer)
    {
        bool landed = false;
        ForEachSolver(producer, [producer, &landed](const uint8_t* solver, const SolverView& view) {
            auto found = g_poses.find(solver);
            if (found == g_poses.end())
                return;

            SolverPose& pose = found->second;
            if (!pose.pending || pose.producer != producer || pose.palette != view.palette ||
                pose.bindings != view.bindings || pose.bindingCount != view.bindingCount)
                return;

            bool moved = false;
            for (TipPose& tip : pose.tips)
            {
                if (tip.tip < 0)
                    continue;
                const Matrix& now = view.palette[tip.tip];
                tip.captured = !SameMatrix(now, tip.rest) && Finite(now);
                if (tip.captured)
                {
                    tip.solved = now;
                    moved = true;
                }
            }

            if (moved)
            {
                pose.pending = false;
                pose.capturedAt = ::GetTickCount64();
                landed = true;
            }
        });

        if (landed)
        {
            g_pendingProducers.erase(producer);
            g_solvesCaptured.fetch_add(1, std::memory_order_relaxed);
        }
        return landed;
    }

    // On a gated frame: give each reset tip its last solved pose back.
    void HoldStripPoses(const uint8_t* producer)
    {
        std::lock_guard<std::mutex> guard(g_poseMutex);
        const uint64_t now = ::GetTickCount64();

        // A joint driven by more than one binding of this producer is
        // ambiguous, so it is left to the engine.
        std::unordered_map<const Matrix*, int> claims;
        ForEachSolver(producer, [&claims](const uint8_t* solver, const SolverView& view) {
            auto found = g_poses.find(solver);
            if (found == g_poses.end())
                return;
            for (const TipPose& tip : found->second.tips)
            {
                if (tip.captured)
                    ++claims[view.palette + tip.tip];
            }
        });

        ForEachSolver(producer, [&](const uint8_t* solver, const SolverView& view) {
            auto found = g_poses.find(solver);
            if (found == g_poses.end())
                return;

            const SolverPose& pose = found->second;
            if (pose.pending || pose.producer != producer || pose.palette != view.palette ||
                pose.bindings != view.bindings || pose.bindingCount != view.bindingCount ||
                pose.jointCount != view.jointCount || now - pose.capturedAt > kPoseFreshMs)
                return;

            for (int32_t i = 0; i < view.bindingCount; ++i)
            {
                const TipPose& tip = pose.tips[static_cast<size_t>(i)];
                const StripBinding& binding = view.bindings[i];
                if (!tip.captured || binding.anchor != tip.anchor || binding.tip != tip.tip ||
                    claims[view.palette + tip.tip] != 1)
                    continue;

                Matrix& current = view.palette[tip.tip];
                const Matrix& anchor = view.palette[tip.anchor];

                // Only a tip the animation has put back to rest is ours to
                // write.
                Matrix rest{};
                if (!Carry(tip.rest, tip.anchorAtSolve, anchor, rest) || !NearMatrix(current, rest))
                    continue;

                Matrix held{};
                if (!Carry(tip.solved, tip.anchorAtSolve, anchor, held))
                    continue;

                current = held;
                g_tipsRestored.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    void __fastcall StripWorkerHook(uint8_t* context, uint8_t* task)
    {
        g_stripWorker.unsafe_call(context, task);

        if (!context)
            return;

        const uint8_t* host = *reinterpret_cast<const uint8_t* const*>(context + kWorkerContextHost);
        if (!host)
            return;

        const uint8_t* producer = host - kProducerHostOffset;
        std::lock_guard<std::mutex> guard(g_poseMutex);
        if (g_pendingProducers.find(producer) != g_pendingProducers.end())
            CompleteStripSolve(producer);
    }

    bool StripPoseHoldEnabled()
    {
        return g_stripWorker && config::Get().clothHoldPose;
    }

    void ForgetStalePoses()
    {
        // Called occasionally from the survey thread so solvers that went away
        // do not accumulate.
        std::lock_guard<std::mutex> guard(g_poseMutex);
        const uint64_t now = ::GetTickCount64();
        for (auto it = g_poses.begin(); it != g_poses.end();)
        {
            if (!it->second.pending && now - it->second.capturedAt > 10 * kPoseFreshMs)
                it = g_poses.erase(it);
            else
                ++it;
        }
        for (auto it = g_pendingProducers.begin(); it != g_pendingProducers.end();)
        {
            if (now - it->second > 10 * kPoseFreshMs)
                it = g_pendingProducers.erase(it);
            else
                ++it;
        }
    }

    // A step longer than this is not a plausible per-frame simulation step and
    // is left alone: it means the caller is doing something other than
    // advancing one frame.
    constexpr float kMaximumReasonableStep = 0.1f;

    using SpursTaskTimingFn = uint64_t(__fastcall*)(float*, uint32_t);
    using ClothManagerUpdateFn = void(__fastcall*)(uint8_t*, float, int32_t);
    using ClothProducerUpdateFn = void(__fastcall*)(uint8_t*, float, int32_t);
    using ClothTransformPublishFn = void(__fastcall*)(uint8_t*);

    SafetyHookInline g_spursTaskTiming{};
    SafetyHookInline g_hairSimulationUpdate{};
    SafetyHookInline g_clothManagerUpdate{};
    SafetyHookInline g_clothProducerUpdate{};
    ClothTransformPublishFn g_clothTransformPublish = nullptr;

    const int32_t* g_frameTickDelta60 = nullptr;

    // Per-thread, deliberately: the timing function is shared across the
    // engine's job threads.
    thread_local bool t_inClothManager = false;
    thread_local bool t_inClothProducer = false;
    thread_local bool t_inHair = false;
    thread_local bool t_inJacket = false;
    thread_local bool t_inDirectOwner = false;

    // Hair instances other than the fixed-step one, and whether the current
    // call stands for one whole 60 Hz tick of a gated cutscene.
    thread_local bool t_inOtherHair = false;
    thread_local bool t_hairOnCutsceneClock = false;

    // Set while a cloth call is being run on the cutscene's clock rather than
    // the frame's. Such a call represents one whole 60 Hz tick, so it must keep
    // the solver's native step. Substituting the frame delta into it would
    // advance a quarter of the time it should at 240 fps.
    thread_local bool t_clothOnCutsceneClock = false;

    std::atomic<uint64_t> g_producerCalls{0};
    std::atomic<uint64_t> g_producerGated{0};
    std::atomic<uint64_t> g_stepsSubstituted{0};
    std::atomic<uint64_t> g_hairCalls{0};
    constexpr size_t kMaxChainCounts = 8;
    std::atomic<uint32_t> g_seenChainCounts[kMaxChainCounts]{};

    // What the hair solver is actually handed, per instance. The chain count is
    // the only stable way to tell the instances apart, so it keys the table.
    // Recorded to answer one question: how a run at 240 differs from a run at
    // 60, for the same instance in the same scene.
    struct HairStepRecord
    {
        std::atomic<uint32_t> chains{0};
        std::atomic<uint64_t> calls{0};
        std::atomic<float> stockStep{0.0f};
        std::atomic<float> appliedStep{0.0f};
        std::atomic<uint64_t> stockCount{0};
        std::atomic<uint64_t> appliedCount{0};
    };
    HairStepRecord g_hairSteps[kMaxChainCounts];

    // Set by the hair hook so the timing function knows which instance it is
    // being asked about. Zero when not inside a hair update.
    thread_local uint32_t t_hairChains = 0;

    // A raw window of the hair instance, captured for whichever instance is on
    // the fixed step. The solver's clock is measurably identical at 60 and at
    // 240, so whatever makes the bandana behave differently is a value being
    // fed in rather than the schedule. Dumping the same window at both rates
    // and diffing it is the cheapest way to find which field that is, without
    // having to identify the system that writes it first.
    constexpr size_t kHairSnapshotBytes = 0x400;
    uint8_t g_hairSnapshot[kHairSnapshotBytes]{};
    std::atomic<size_t> g_hairSnapshotSize{0};

    // How much of the instance can actually be read. Queried once: the struct's
    // size is unknown, so reading a fixed window off the end would fault.
    size_t ReadableBytes(const uint8_t* address, size_t wanted)
    {
        MEMORY_BASIC_INFORMATION info{};
        if (::VirtualQuery(address, &info, sizeof(info)) == 0)
            return 0;
        if (info.State != MEM_COMMIT)
            return 0;

        const auto* regionEnd =
            static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
        const size_t available = static_cast<size_t>(regionEnd - address);
        return available < wanted ? available : wanted;
    }

    void CaptureHairSnapshot(const uint8_t* hair)
    {
        const size_t size = ReadableBytes(hair, kHairSnapshotBytes);
        if (size == 0)
            return;

        std::memcpy(g_hairSnapshot, hair, size);
        g_hairSnapshotSize.store(size, std::memory_order_release);
    }

    void RecordHairStep(uint32_t chains, float stockStep, uint64_t stockCount,
                        float appliedStep, uint64_t appliedCount)
    {
        if (chains == 0)
            return;

        for (auto& slot : g_hairSteps)
        {
            uint32_t existing = slot.chains.load(std::memory_order_relaxed);
            if (existing == 0)
            {
                if (!slot.chains.compare_exchange_strong(existing, chains,
                                                         std::memory_order_relaxed))
                    existing = slot.chains.load(std::memory_order_relaxed);
            }
            if (existing != chains && existing != 0)
                continue;

            slot.calls.fetch_add(1, std::memory_order_relaxed);
            slot.stockStep.store(stockStep, std::memory_order_relaxed);
            slot.appliedStep.store(appliedStep, std::memory_order_relaxed);
            slot.stockCount.store(stockCount, std::memory_order_relaxed);
            slot.appliedCount.store(appliedCount, std::memory_order_relaxed);
            return;
        }
    }

    std::atomic<bool> g_deltaChecked{false};

    // Checked on first use rather than at install time. At install the game has
    // not rendered a frame yet, so the delta is legitimately zero and warning
    // about it only produces a misleading line in every user's log.
    void CheckFrameDeltaOnce(float delta)
    {
        if (delta == 0.0f || g_deltaChecked.load(std::memory_order_relaxed))
            return;

        bool expected = false;
        if (!g_deltaChecked.compare_exchange_strong(expected, true, std::memory_order_relaxed))
            return;

        // Anything from 1000 fps down to 10 fps is plausible.
        if (delta > 0.0005f && delta < 0.2f && std::isfinite(delta))
            logging::Info("cloth: frame delta is {:.5f}s ({:.0f} fps)", delta, 1.0f / delta);
        else
            logging::Warn("cloth: frame delta reads {}, which is outside the plausible range",
                          delta);
    }

    bool IsNativeTick()
    {
        return g_frameTickDelta60 == nullptr || *g_frameTickDelta60 != 0;
    }

    // Diagnostic: whether this solver is the one being held still.
    bool Frozen(config::Settings::Solver solver)
    {
        return config::Get().freezeSolver == solver;
    }

    // Who asks the task timing for a step, and how often. Every timed engine
    // simulation goes through it, so a caller running at the frame rate in a
    // scene where something moves too fast is the first suspect.
    struct CallerSlot
    {
        std::atomic<uintptr_t> rva{0};
        std::atomic<uint64_t> calls{0};
        std::atomic<uint32_t> maxSteps{0};
        uint64_t last = 0;
    };
    constexpr size_t kCallerSlots = 48;
    CallerSlot g_callers[kCallerSlots];

    void RecordCaller(uintptr_t rva, uint32_t maxSteps)
    {
        const size_t start = (rva * 2654435761u) % kCallerSlots;
        for (size_t i = 0; i < kCallerSlots; ++i)
        {
            CallerSlot& slot = g_callers[(start + i) % kCallerSlots];
            uintptr_t expected = 0;
            if (slot.rva.load(std::memory_order_relaxed) == rva ||
                slot.rva.compare_exchange_strong(expected, rva, std::memory_order_relaxed) ||
                expected == rva)
            {
                slot.calls.fetch_add(1, std::memory_order_relaxed);
                slot.maxSteps.store(maxSteps, std::memory_order_relaxed);
                return;
            }
        }
    }

    uint64_t __fastcall SpursTaskTimingHook(float* taskStep, uint32_t maxSteps)
    {
        const uintptr_t caller =
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - module_info::Base();
        if (!t_inStepSeconds)
            RecordCaller(caller, maxSteps);

        uint64_t stepCount = g_spursTaskTiming.unsafe_call<uint64_t>(taskStep, maxSteps);
        if (!taskStep)
            return stepCount;

        if (t_inOtherClothOwner && config::Get().otherClothFollowsFrameTime &&
            !(g_otherClothSolver && config::Get().otherClothOnTicks))
        {
            const float exactDelta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
            const float stockStep = *taskStep;
            if (exactDelta > 0.0f && std::isfinite(exactDelta) && std::isfinite(stockStep) &&
                stockStep > exactDelta && stockStep <= kMaximumReasonableStep)
            {
                *taskStep = exactDelta;
                g_stepsSubstituted.fetch_add(1, std::memory_order_relaxed);
                return 1;
            }
            return stepCount;
        }

        // Diagnostic: hand one caller, named in the ini by the address it
        // calls from, the real frame time as a single step. Read live.
        const uintptr_t probe = config::Get().probeTaskCaller;
        if (probe != 0 && caller == probe)
        {
            const float exactDelta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
            const float stockStep = *taskStep;
            if (exactDelta > 0.0f && std::isfinite(exactDelta) && std::isfinite(stockStep) &&
                stockStep > exactDelta && stockStep <= kMaximumReasonableStep)
            {
                *taskStep = exactDelta;
                g_stepsSubstituted.fetch_add(1, std::memory_order_relaxed);
                return 1;
            }
            return stepCount;
        }

        // The direct cloth owner. In gate mode its non-native frames never get
        // here, and the native ones need exactly the stock answer: one tick.
        // In delta mode it is advanced by the real frame time every frame.
        if (t_inDirectOwner)
        {
            if (config::Get().directClothTiming != config::Settings::DirectClothTiming::Delta)
                return stepCount;

            const float exactDelta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
            const float stockStep = *taskStep;
            if (exactDelta > 0.0f && std::isfinite(exactDelta) && std::isfinite(stockStep) &&
                stockStep > exactDelta && stockStep <= kMaximumReasonableStep)
            {
                *taskStep = exactDelta;
                g_stepsSubstituted.fetch_add(1, std::memory_order_relaxed);
                return 1;
            }
            return stepCount;
        }

        // The hair solver is unstable on a short step, so it gets a fixed one
        // near 1/60 no matter the framerate. Returning a single step stops the
        // engine compensating by running several.
        if (t_inHair && config::Get().hairFixedStep)
        {
            const float stockStep = *taskStep;

            *taskStep = kSixtyHertzStep;

            // The substep count was clamped to one unconditionally. That is the
            // only remaining difference between this path in a gated cutscene
            // and a stock 60 Hz frame, so it is now a setting rather than an
            // assumption.
            const uint64_t applied = config::Get().hairClampSubsteps
                                         ? (maxSteps < 1 ? maxSteps : 1)
                                         : stepCount;

            RecordHairStep(t_hairChains, stockStep, stepCount, *taskStep, applied);
            return applied;
        }

        // Every other hair and chain instance. The hair solver turns its step
        // into a count of 60 Hz ticks and a fraction of one, and the stock
        // timing never reports less than one tick, so above 60 fps these
        // advanced a whole tick per frame: four times their speed at 240.
        // Handed the real frame time they get one substep worth the right
        // fraction of a tick. Calls standing in for a whole tick of a gated
        // cutscene keep the stock answer, which is exactly one tick.
        if (t_inOtherHair && !t_hairOnCutsceneClock && config::Get().hairFollowsFrameTime)
        {
            const float exactDelta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
            const float stockStep = *taskStep;
            if (exactDelta > 0.0f && std::isfinite(exactDelta) && std::isfinite(stockStep) &&
                stockStep > exactDelta && stockStep <= kMaximumReasonableStep && maxSteps != 0)
            {
                *taskStep = exactDelta;
                g_stepsSubstituted.fetch_add(1, std::memory_order_relaxed);
                return 1;
            }
            return stepCount;
        }

        // The jacket solver keeps its own stepping, always, and this has to be
        // tested before anything to do with cloth. Its update runs nested inside
        // the cloth scope, so without this it silently inherits cloth's
        // treatment: in a cutscene that meant a 60 Hz step handed to a solver
        // being called every frame, four times what it should advance. It
        // receives a correct per-frame delta from its own caller either way.
        if (t_inJacket && config::Get().excludeJacketFromTaskTiming)
            return stepCount;

        if (!config::Get().substituteTaskTiming)
            return stepCount;

        // Correct only what is known to need it. A blanket version of this was
        // the cause of the jacket, the NPC coats and Meryl's earring
        // misbehaving, because those solvers already receive a correct
        // per-frame delta. Turning it off entirely was equally wrong, because
        // cloth depends on it. So: deny by default, and cloth opts in.
        const bool inClothScope = t_inClothManager || t_inClothProducer;
        if (!inClothScope &&
            config::Get().taskTimingScope == config::Settings::TaskTimingScope::Cloth)
            return stepCount;

        // A cloth call running on the cutscene's clock stands for one whole
        // 60 Hz tick and needs that tick's duration. Leaving the step alone is
        // not enough, because the step this function produces is itself derived
        // from frame time and would advance a quarter of a tick at 240 fps.
        if (inClothScope && t_clothOnCutsceneClock)
        {
            *taskStep = kSixtyHertzStep;
            g_stepsSubstituted.fetch_add(1, std::memory_order_relaxed);
            return maxSteps < 1 ? maxSteps : 1;
        }

        // Gate mode limits cloth's rate by gating, so it keeps its own step.
        if (inClothScope && config::Get().clothMode == config::Settings::ClothMode::Gate)
            return stepCount;

        const float exactDelta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
        const float stockStep = *taskStep;

        CheckFrameDeltaOnce(exactDelta);

        const bool overAdvancing = exactDelta > 0.0f && std::isfinite(exactDelta) &&
                                   std::isfinite(stockStep) && stockStep > exactDelta &&
                                   stockStep <= kMaximumReasonableStep;
        if (!overAdvancing)
            return stepCount;

        // One step of exactly this frame's duration: the task advances by real
        // time rather than by a step sized for 60 Hz.
        *taskStep = exactDelta;
        g_stepsSubstituted.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }

    // Records a chain count if it has not been seen before, so the log shows
    // every distinct hair instance in play rather than only the most recent.
    void RecordChainCount(uint32_t value)
    {
        if (value == 0)
            return;

        for (auto& slot : g_seenChainCounts)
        {
            uint32_t existing = slot.load(std::memory_order_relaxed);
            if (existing == value)
                return;
            if (existing == 0 &&
                slot.compare_exchange_strong(existing, value, std::memory_order_relaxed))
                return;
        }
    }

    // Its solver. Vamp's dog tags hang from it, and they are what showed that
    // the real frame time is not enough: run every frame with a quarter tick,
    // the tags' contact with his chest pushes four times as often and they
    // never come to rest. So by default it runs on native 60 Hz ticks, as at
    // 60 fps, and on the frames in between only its last step is published
    // again: the tip bones recomputed from its latest particle buffer against
    // where their anchors are now, and the owner's transform copied for the
    // renderer, exactly as the end of a real update does.
    //
    // Layout, checked at install: the solver takes the cloth first and a step
    // context fourth, whose first field is the particle buffer the step ended
    // on; its last call publishes the tips from (cloth, context), reading only
    // that field. The owner keeps the cloth at +0xC8, pending commands at
    // +0xDC, and copies the cloth's root matrix (pointer at +0x190) to +0x260.
    constexpr const char* kOtherClothSolverSignature =
        "48 8B C4 4C 89 40 18 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 56 41 57 48 8D A8 88 "
        "FE FF FF";
    constexpr const char* kOtherClothPublishTail =
        "48 8B CE E8 ?? ?? ?? ?? 48 8B D6 49 8B CF E8";
    constexpr size_t kOtherClothSolverWindow = 0x400;
    // mov eax,[rcx+0x1C8]; mov rbx,rcx; mov rsi,[rdx]; mov rdi,[rcx+0x1D0]
    constexpr const char* kOtherClothPublishEntry =
        "8B 81 C8 01 00 00 48 8B D9 48 8B 32 48 8B B9 D0 01 00 00";
    constexpr ptrdiff_t kOtherOwnerCloth = 0xC8;
    constexpr ptrdiff_t kOtherClothRoot = 0x190;
    constexpr ptrdiff_t kOtherClothRenderTransform = 0x260;
    constexpr ptrdiff_t kOtherClothBuffers = 0x118;

    using OtherClothPublishFn = void(__fastcall*)(uint8_t* cloth, void* context);
    OtherClothPublishFn g_otherClothPublish = nullptr;
    std::mutex g_otherClothMutex;
    std::unordered_map<const uint8_t*, void*> g_otherClothBuffer;
    std::atomic<uint64_t> g_otherClothHeld{0};
    // Why a frame between ticks could not be republished: no cloth or
    // publisher, no step seen yet for this cloth, or a buffer that is not one
    // of the cloth's pair.
    std::atomic<uint64_t> g_otherMissNoCloth{0}, g_otherMissNoStep{0}, g_otherMissBuffer{0};

    // The tips this solver last published, so a frame on which nothing has
    // reset them is left alone. The publisher reads each tip's anchor from the
    // palette, and an anchor can be another binding's tip published later in
    // the same pass. Run again over its own output, it feeds last frame's
    // result back in and the tags never settle; the animation's reset of the
    // palette is what breaks that loop at 60 fps. So it only runs again after
    // something has rewritten one of its tips.
    std::unordered_map<const uint8_t*, std::vector<Matrix>> g_otherClothTips;
    std::atomic<uint64_t> g_otherClothUntouched{0};

    bool ReadOtherTips(const uint8_t* cloth, std::vector<Matrix>* out, const std::vector<Matrix>* compare)
    {
        const int32_t count = *reinterpret_cast<const int32_t*>(cloth + kSolverBindingCount);
        const auto* bindings = *reinterpret_cast<const StripBinding* const*>(cloth + kSolverBindings);
        const Matrix* palette = *reinterpret_cast<const Matrix* const*>(cloth + kOtherClothRoot);
        const int32_t joints = *reinterpret_cast<const int32_t*>(cloth + kSolverJointCount);
        if (count <= 0 || count > kMaximumBindings || !bindings || !palette || joints <= 0 ||
            joints > kMaximumJoints)
            return false;
        if (compare && compare->size() != static_cast<size_t>(count))
            return false;
        if (out)
            out->resize(static_cast<size_t>(count));
        for (int32_t i = 0; i < count; ++i)
        {
            const int16_t tip = bindings[i].tip;
            if (tip < 0 || tip >= joints)
                return false;
            if (out)
                (*out)[static_cast<size_t>(i)] = palette[tip];
            if (compare && !SameMatrix((*compare)[static_cast<size_t>(i)], palette[tip]))
                return false;
        }
        return true;
    }

    // Diagnostic: every caller of the solver, the cloth it was given and that
    // cloth's palette, by rate.
    struct SolverCall
    {
        uintptr_t caller = 0;
        const uint8_t* cloth = nullptr;
        const void* palette = nullptr;
        uint64_t calls = 0;
    };
    std::vector<SolverCall> g_solverCalls;

    void __fastcall OtherClothSolverHook(uint8_t* cloth, void* b, void* c, void** context,
                                         uintptr_t e)
    {
        {
            const uintptr_t caller =
                reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - module_info::Base();
            const void* palette = cloth ? *reinterpret_cast<void* const*>(cloth + kOtherClothRoot) : nullptr;
            std::lock_guard<std::mutex> guard(g_otherClothMutex);
            bool found = false;
            for (SolverCall& call : g_solverCalls)
            {
                if (call.caller == caller && call.cloth == cloth && call.palette == palette)
                {
                    ++call.calls;
                    found = true;
                    break;
                }
            }
            if (!found && g_solverCalls.size() < 32)
                g_solverCalls.push_back({caller, cloth, palette, 1});
        }

        if (config::Get().freezeSolver == config::Settings::Solver::OtherCloth)
            return;

        g_otherClothSolver.unsafe_call(cloth, b, c, context, e);
        if (cloth && context)
        {
            std::lock_guard<std::mutex> guard(g_otherClothMutex);
            g_otherClothBuffer[cloth] = context[0];
            if (!ReadOtherTips(cloth, &g_otherClothTips[cloth], nullptr))
                g_otherClothTips.erase(cloth);
        }
    }

    bool HoldOtherCloth(uint8_t* owner)
    {
        // Pending commands are left for the next tick's real update, which
        // is at most three frames away.
        uint8_t* cloth = *reinterpret_cast<uint8_t**>(owner + kOtherOwnerCloth);
        if (!cloth || !g_otherClothPublish)
        {
            g_otherMissNoCloth.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        void* buffer = nullptr;
        {
            std::lock_guard<std::mutex> guard(g_otherClothMutex);
            auto found = g_otherClothBuffer.find(cloth);
            if (found == g_otherClothBuffer.end())
            {
                g_otherMissNoStep.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            buffer = found->second;
        }

        // The buffer has to still be one of the cloth's own pair.
        void* const* pair = reinterpret_cast<void* const*>(cloth + kOtherClothBuffers);
        if (!buffer || (buffer != pair[0] && buffer != pair[1]))
        {
            g_otherMissBuffer.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        {
            std::lock_guard<std::mutex> guard(g_otherClothMutex);
            auto tips = g_otherClothTips.find(cloth);
            if (tips != g_otherClothTips.end() && ReadOtherTips(cloth, nullptr, &tips->second))
            {
                g_otherClothUntouched.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
        }

        void* context[8]{buffer};
        g_otherClothPublish(cloth, context);
        {
            std::lock_guard<std::mutex> guard(g_otherClothMutex);
            if (!ReadOtherTips(cloth, &g_otherClothTips[cloth], nullptr))
                g_otherClothTips.erase(cloth);
        }

        const uint8_t* root = *reinterpret_cast<const uint8_t* const*>(cloth + kOtherClothRoot);
        if (root)
            std::memcpy(cloth + kOtherClothRenderTransform, root, 0x40);
        g_otherClothHeld.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void __fastcall OtherClothOwnerHook(uint8_t* owner)
    {
        g_otherClothCalls.fetch_add(1, std::memory_order_relaxed);
        if (config::Get().freezeSolver == config::Settings::Solver::OtherCloth)
            return;

        if (owner && g_otherClothSolver && config::Get().otherClothOnTicks && !IsNativeTick() &&
            HoldOtherCloth(owner))
            return;

        const bool previous = t_inOtherClothOwner;
        t_inOtherClothOwner = true;
        g_otherClothOwner.unsafe_call(owner);
        t_inOtherClothOwner = previous;
    }

    std::atomic<uint64_t> g_hairGated{0};

    // Hair pose hold.
    //
    // The hair solver is a Verlet integrator that only steps correctly in
    // whole 60 Hz ticks. Handed a fraction of a tick it scales gravity but not
    // the carried velocity, so it moves too fast and flickers on quick head
    // turns; handed a whole tick every frame (the bandana) it ripples four
    // times too fast at 240. So it runs on native 60 Hz ticks only, as at 60
    // fps. Its output is a block of bone matrices in the character's palette,
    // which the animation resets every frame, so on the frames in between the
    // last solved block is written back, carried along with the frame the
    // hair hangs from, exactly as strip cloth is.
    //
    // Layout, checked against the job that writes it: palette pointer at
    // +0xB0, palette size (int16) at +0xA8, first hair joint (int16) at +0xAA,
    // hair joint count at +0x90, the frame it hangs from (pointer to a
    // matrix) at +0xC8, and the job flag at +0x264 bit 3. A queued solve is
    // written by the job worker, whose second argument is the job, with the
    // hair at +0x40.
    constexpr const char* kHairJobWorkerSignature =
        "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 56 41 57 48 8D AC 24 40 DA FF FF "
        "B8 C0 26 00 00";
    constexpr ptrdiff_t kHairPalette = 0xB0;
    constexpr ptrdiff_t kHairPaletteSize = 0xA8;
    constexpr ptrdiff_t kHairFirstJoint = 0xAA;
    constexpr ptrdiff_t kHairJointCount = 0x90;
    constexpr ptrdiff_t kHairFrame = 0xC8;
    // With no parent joint (first joint 0) the job takes the hair's root from
    // this matrix instead of the palette.
    constexpr ptrdiff_t kHairExternalRoot = 0xB8;
    constexpr ptrdiff_t kHairFlags = 0x264;
    constexpr uint32_t kHairQueuedFlag = 0x8;
    constexpr ptrdiff_t kHairJobHair = 0x40;

    struct HairPose
    {
        Matrix* palette = nullptr;
        int32_t first = 0;
        int32_t count = 0;
        Matrix frameAtSolve{};
        std::vector<Matrix> solved;
        bool pending = false;
        bool captured = false;
        uint64_t capturedAt = 0;
    };

    std::mutex g_hairPoseMutex;
    std::unordered_map<const uint8_t*, HairPose> g_hairPoses;
    SafetyHookInline g_hairJobWorker{};
    std::atomic<uint64_t> g_hairHeld{0};
    std::atomic<uint64_t> g_hairCaptured{0};

    struct HairView
    {
        Matrix* palette = nullptr;
        int32_t first = 0;
        int32_t count = 0;
        const Matrix* frame = nullptr;
    };

    bool ReadHair(const uint8_t* hair, HairView& view)
    {
        view.palette = *reinterpret_cast<Matrix* const*>(hair + kHairPalette);
        const int32_t size = *reinterpret_cast<const int16_t*>(hair + kHairPaletteSize);
        view.first = *reinterpret_cast<const int16_t*>(hair + kHairFirstJoint);
        view.count = static_cast<int32_t>(*reinterpret_cast<const uint32_t*>(hair + kHairJointCount));
        view.frame = view.first == 0
                         ? *reinterpret_cast<const Matrix* const*>(hair + kHairExternalRoot)
                         : *reinterpret_cast<const Matrix* const*>(hair + kHairFrame);
        return view.palette && view.frame && size > 0 && view.first >= 0 && view.count > 0 &&
               view.count <= 256 && view.first + view.count <= size;
    }

    // Diagnostic: one line per hair instance the first time it is seen, and
    // once a second per instance how its captures went.
    struct HairDiag
    {
        uint64_t sync = 0, worker = 0, changed = 0, same = 0;
    };
    std::unordered_map<const uint8_t*, HairDiag> g_hairDiag;

    void DescribeHair(const uint8_t* hair, uint32_t chains)
    {
        static std::mutex mutex;
        static std::unordered_map<const uint8_t*, bool> seen;
        std::lock_guard<std::mutex> guard(mutex);
        if (seen[hair])
            return;
        seen[hair] = true;

        const Matrix* palette = *reinterpret_cast<const Matrix* const*>(hair + kHairPalette);
        const int32_t size = *reinterpret_cast<const int16_t*>(hair + kHairPaletteSize);
        const int32_t first = *reinterpret_cast<const int16_t*>(hair + kHairFirstJoint);
        const uint32_t count = *reinterpret_cast<const uint32_t*>(hair + kHairJointCount);
        const Matrix* frame = *reinterpret_cast<const Matrix* const*>(hair + kHairFrame);
        const uint32_t flags = *reinterpret_cast<const uint32_t*>(hair + kHairFlags);
        const ptrdiff_t frameIndex = palette && frame ? frame - palette : -1;
        const Matrix* root = *reinterpret_cast<const Matrix* const*>(hair + kHairExternalRoot);
        logging::Info("hair: instance {} chains {} flags {:#x} palette {} size {} first {} count {} "
                      "frame {} (palette index {}) root {}",
                      static_cast<const void*>(hair), chains, flags,
                      static_cast<const void*>(palette), size, first, count,
                      static_cast<const void*>(frame), frameIndex, static_cast<const void*>(root));
        // The job only reads this matrix when there is no parent joint.
        if (root && palette && first == 0)
        {
            logging::Info("hair:   root translation {:.3f} {:.3f} {:.3f}, palette[0] {:.3f} {:.3f} {:.3f}",
                          root->m[12], root->m[13], root->m[14], palette->m[12], palette->m[13],
                          palette->m[14]);
        }
    }

    void BeginHairSolve(const uint8_t* hair)
    {
        HairView view{};
        if (!ReadHair(hair, view))
            return;

        std::lock_guard<std::mutex> guard(g_hairPoseMutex);
        HairPose& pose = g_hairPoses[hair];
        pose.palette = view.palette;
        pose.first = view.first;
        pose.count = view.count;
        pose.frameAtSolve = *view.frame;
        pose.pending = true;
    }

    // Called with the mutex held, once the solve has written the palette.
    void CompleteHairSolve(const uint8_t* hair)
    {
        auto found = g_hairPoses.find(hair);
        if (found == g_hairPoses.end() || !found->second.pending)
            return;

        HairPose& pose = found->second;
        HairView view{};
        pose.pending = false;
        if (!ReadHair(hair, view) || view.palette != pose.palette || view.first != pose.first ||
            view.count != pose.count)
        {
            pose.captured = false;
            return;
        }

        const bool same = pose.solved.size() == static_cast<size_t>(view.count) &&
                          std::memcmp(pose.solved.data(), view.palette + view.first,
                                      sizeof(Matrix) * static_cast<size_t>(view.count)) == 0;
        ++(same ? g_hairDiag[hair].same : g_hairDiag[hair].changed);
        pose.solved.assign(view.palette + view.first, view.palette + view.first + view.count);
        pose.captured = true;
        for (const Matrix& matrix : pose.solved)
        {
            if (!Finite(matrix))
                pose.captured = false;
        }
        pose.capturedAt = ::GetTickCount64();
        g_hairCaptured.fetch_add(1, std::memory_order_relaxed);
    }

    void HoldHairPose(const uint8_t* hair)
    {
        HairView view{};
        if (!ReadHair(hair, view))
            return;

        std::lock_guard<std::mutex> guard(g_hairPoseMutex);
        auto found = g_hairPoses.find(hair);
        if (found == g_hairPoses.end())
            return;

        const HairPose& pose = found->second;
        if (!pose.captured || pose.pending || pose.palette != view.palette ||
            pose.first != view.first || pose.count != view.count ||
            ::GetTickCount64() - pose.capturedAt > kPoseFreshMs)
            return;

        const Matrix frame = *view.frame;
        for (int32_t i = 0; i < pose.count; ++i)
        {
            Matrix held{};
            if (Carry(pose.solved[static_cast<size_t>(i)], pose.frameAtSolve, frame, held))
                view.palette[view.first + i] = held;
        }
        g_hairHeld.fetch_add(1, std::memory_order_relaxed);
    }

    void __fastcall HairJobWorkerHook(uint8_t* context, uint8_t* job)
    {
        g_hairJobWorker.unsafe_call(context, job);
        if (!job)
            return;

        const uint8_t* hair = *reinterpret_cast<const uint8_t* const*>(job + kHairJobHair);
        if (!hair)
            return;

        std::lock_guard<std::mutex> guard(g_hairPoseMutex);
        if (g_hairPoses.count(hair))
            ++g_hairDiag[hair].worker;
        CompleteHairSolve(hair);
    }

    void ForgetStaleHairPoses()
    {
        std::lock_guard<std::mutex> guard(g_hairPoseMutex);
        const uint64_t now = ::GetTickCount64();
        for (auto it = g_hairPoses.begin(); it != g_hairPoses.end();)
        {
            if (!it->second.pending && now - it->second.capturedAt > 10 * kPoseFreshMs)
                it = g_hairPoses.erase(it);
            else
                ++it;
        }
    }

    void __fastcall HairSimulationUpdateHook(uint8_t* hair)
    {
        g_hairCalls.fetch_add(1, std::memory_order_relaxed);

        if (Frozen(config::Settings::Solver::Hair))
            return;

        const config::Settings& settings = config::Get();
        const uint32_t chains =
            hair ? *reinterpret_cast<uint32_t*>(hair + kHairChainCountOffset) : 0;
        const bool fixedStep =
            hair && chains == static_cast<uint32_t>(settings.hairFixedStepChainCount);

        // Hair hangs off animated bones exactly as cloth does, so during a
        // cutscene it can advance at the rate the animation moves them.
        // Otherwise it takes several steps against a motionless head and then
        // lurches. The fixed-step instance has its own setting: it takes a
        // whole tick per call either way, and holding it to 60 Hz leaves it
        // trailing a head that moves every frame, which a character riding a
        // vehicle does even in a cutscene.
        if (hair)
        {
            DescribeHair(hair, chains);
            if (settings.motionTrace)
            {
                mgs4::motion_trace::NotePalette(
                    *reinterpret_cast<const void* const*>(hair + kHairPalette),
                    *reinterpret_cast<const int16_t*>(hair + kHairPaletteSize), "hair", hair);
            }
        }

        // Native 60 Hz ticks only, with the last pose held in between.
        if (hair && g_hairJobWorker && settings.hairHoldPose)
        {
            if (!IsNativeTick())
            {
                g_hairGated.fetch_add(1, std::memory_order_relaxed);
                HoldHairPose(hair);
                return;
            }

            RecordChainCount(chains);
            BeginHairSolve(hair);

            const bool previous = t_inHair;
            const bool previousOther = t_inOtherHair;
            const bool previousClock = t_hairOnCutsceneClock;
            // A whole tick, as at 60 fps: the fixed step for the bandana, the
            // stock answer for everything else.
            t_inHair = fixedStep;
            t_inOtherHair = false;
            t_hairOnCutsceneClock = false;
            t_hairChains = chains;
            g_hairSimulationUpdate.unsafe_call(hair);
            t_inHair = previous;
            t_inOtherHair = previousOther;
            t_hairOnCutsceneClock = previousClock;
            t_hairChains = 0;

            if ((*reinterpret_cast<const uint32_t*>(hair + kHairFlags) & kHairQueuedFlag) == 0)
            {
                std::lock_guard<std::mutex> guard(g_hairPoseMutex);
                ++g_hairDiag[hair].sync;
                CompleteHairSolve(hair);
            }
            return;
        }

        const bool follow =
            fixedStep ? settings.bandanaFollowsCutscene : settings.hairFollowsCutscene;
        const bool onCutsceneClock = follow && mgs4::IsCutsceneAdvancing();
        if (onCutsceneClock && !IsNativeTick())
        {
            g_hairGated.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const bool previous = t_inHair;
        const bool previousOther = t_inOtherHair;
        const bool previousClock = t_hairOnCutsceneClock;
        if (hair)
        {
            RecordChainCount(chains);

            // Only the one instance that needs the fixed step gets it. Other
            // characters' hair and jewellery are separate instances with their
            // own chain counts and take the real frame time instead.
            t_inHair = fixedStep;
            t_inOtherHair = !fixedStep;
            t_hairOnCutsceneClock = onCutsceneClock;
            t_hairChains = chains;

            if (t_inHair && settings.dumpHairInstance)
                CaptureHairSnapshot(hair);
        }

        g_hairSimulationUpdate.unsafe_call(hair);
        t_inHair = previous;
        t_inOtherHair = previousOther;
        t_hairOnCutsceneClock = previousClock;
        t_hairChains = 0;
    }

    // Runs the owner with its skip flag set, then does what the solver's tail
    // would have done, against the buffer it last wrote: publish the bones,
    // and copy the garment's transform into the renderer's slot. The garment
    // is drawn where its owner now is, with the shape it last simulated, and
    // the buffer pair is left exactly as the last real step left it.
    void HoldDirectCloth(uint8_t* owner, uint8_t* cloth)
    {
        int32_t& skip = *reinterpret_cast<int32_t*>(owner + kOwnerSkipOffset);
        skip = 1;
        g_directClothOwner.unsafe_call(owner);
        skip = 0;

        const uint32_t index =
            *reinterpret_cast<uint32_t*>(owner + kOwnerBufferIndexOffset) & 1u;
        uint8_t* buffer = *reinterpret_cast<uint8_t**>(cloth + kClothBufferTableOffset +
                                                       index * sizeof(uint8_t*));
        if (buffer)
            g_bonePublish(cloth, &buffer);

        const uint8_t* source =
            *reinterpret_cast<const uint8_t* const*>(cloth + g_transformSourceOffset);
        if (source)
            std::memcpy(cloth + g_transformDestOffset, source, kTransformBytes);
    }

    void __fastcall DirectClothOwnerHook(uint8_t* owner)
    {
        g_directCalls.fetch_add(1, std::memory_order_relaxed);

        uint8_t* cloth =
            owner ? *reinterpret_cast<uint8_t**>(owner + kOwnerClothOffset) : nullptr;
        const bool hold = cloth &&
                          config::Get().directClothTiming ==
                              config::Settings::DirectClothTiming::Gate &&
                          !IsNativeTick() &&
                          *reinterpret_cast<int32_t*>(owner + kOwnerSkipOffset) == 0 &&
                          *reinterpret_cast<uint16_t*>(cloth) != 0;
        if (hold)
        {
            g_directHeld.fetch_add(1, std::memory_order_relaxed);
            HoldDirectCloth(owner, cloth);
            return;
        }

        const bool previous = t_inDirectOwner;
        t_inDirectOwner = true;
        g_directClothOwner.unsafe_call(owner);
        t_inDirectOwner = previous;
    }

    bool CallsTarget(const uint8_t* begin, size_t length, const uint8_t* target)
    {
        for (size_t i = 0; i + 5 <= length; ++i)
        {
            if (begin[i] == 0xE8 && memory::ResolveRipRelative(begin + i + 1, begin + i + 5) == target)
                return true;
        }
        return false;
    }

    // Everything the hold path depends on, found and checked in the owner's
    // and the solver's own code. Nothing is installed unless all of it agrees.
    bool InstallDirectCloth(uint8_t* spursTaskTiming)
    {
        uint8_t* owner =
            codescan::FindUnique("cloth", "directClothOwnerUpdate", kDirectClothOwnerSignature);
        uint8_t* solver =
            codescan::FindUnique("cloth", "directClothSolver", kDirectClothSolverSignature);
        if (!owner || !solver)
            return false;

        const bool ownerShape =
            codescan::CountIn(owner, kDirectClothOwnerWindow, kOwnerClothLoad) != 0 &&
            codescan::CountIn(owner, kDirectClothOwnerWindow, kOwnerSkipTest) == 1 &&
            codescan::CountIn(owner, kDirectClothOwnerWindow, kOwnerBufferFlip) == 1 &&
            CallsTarget(owner, kDirectClothOwnerWindow, spursTaskTiming) &&
            CallsTarget(owner, kDirectClothOwnerWindow, solver);
        if (!ownerShape)
        {
            logging::Error("cloth: the direct cloth owner does not have the expected shape");
            return false;
        }

        uint8_t* tail = codescan::FindOnceIn(solver, kDirectClothSolverWindow, kSolverPublishTail);
        if (!tail || codescan::CountIn(solver, kDirectClothSolverWindow, kSolverBufferLoad) != 2)
        {
            logging::Error("cloth: the direct cloth solver's publish was not found");
            return false;
        }

        // The four transform stores follow, sixteen bytes apart from the first.
        int32_t source = 0;
        std::memcpy(&source, tail + 14, sizeof(source));
        uint8_t* firstStore =
            codescan::FindOnceIn(tail, 0x60, "66 0F 7F 83 ?? ?? 00 00 0F 28 48 10");
        if (!firstStore)
        {
            logging::Error("cloth: the direct cloth solver's transform copy was not found");
            return false;
        }
        int32_t dest = 0;
        std::memcpy(&dest, firstStore + 4, sizeof(dest));
        for (int row = 1; row < 4; ++row)
        {
            const int32_t expected = dest + row * 0x10;
            bool found = false;
            for (size_t i = 0; i + 8 <= 0x40 && !found; ++i)
            {
                const uint8_t* p = firstStore + i;
                int32_t value = 0;
                std::memcpy(&value, p + 4, sizeof(value));
                found = p[0] == 0x66 && p[1] == 0x0F && p[2] == 0x7F &&
                        (p[3] == 0x83 || p[3] == 0x8B) && value == expected;
            }
            if (!found)
            {
                logging::Error("cloth: the direct cloth transform copy is not four rows");
                return false;
            }
        }

        g_bonePublish = reinterpret_cast<BonePublishFn>(memory::ResolveRipRelative(tail + 7, tail + 11));
        g_transformSourceOffset = source;
        g_transformDestOffset = dest;
        logging::Address("directClothBonePublish", reinterpret_cast<uintptr_t>(g_bonePublish));

        g_directClothOwner =
            safetyhook::create_inline(owner, reinterpret_cast<void*>(&DirectClothOwnerHook));
        if (!g_directClothOwner)
        {
            logging::Error("cloth: failed to hook the direct cloth owner");
            g_bonePublish = nullptr;
            return false;
        }

        logging::Info("cloth: direct cloth held to 60 Hz between ticks (transform +{:#x} -> "
                      "+{:#x})",
                      g_transformSourceOffset, g_transformDestOffset);
        return true;
    }

    void __fastcall ClothManagerUpdateHook(uint8_t* manager, float updateArgument,
                                           int32_t updateType)
    {
        if (Frozen(config::Settings::Solver::ClothManager))
            return;

        // In a cutscene the skeletons these pieces hang from are rebuilt at
        // 60 Hz, so between ticks the last published pose is still in place.
        // Stepping on every frame instead fed the solver a quarter step against
        // unmoved anchors, which kept chains such as Vamp's necklace restless.
        const bool followCutscene =
            config::Get().clothFollowsCutscene && mgs4::IsCutsceneAdvancing();
        if (followCutscene && !IsNativeTick())
            return;

        const bool previous = t_inClothManager;
        const bool previousClock = t_clothOnCutsceneClock;
        t_inClothManager = true;
        if (followCutscene)
            t_clothOnCutsceneClock = true;
        g_clothManagerUpdate.unsafe_call(manager, updateArgument, updateType);
        t_clothOnCutsceneClock = previousClock;
        t_inClothManager = previous;
    }

    void __fastcall ClothProducerUpdateHook(uint8_t* producer, float updateArgument,
                                            int32_t updateType)
    {
        g_producerCalls.fetch_add(1, std::memory_order_relaxed);

        if (producer && config::Get().motionTrace)
        {
            ForEachSolver(producer, [producer](const uint8_t*, const SolverView& view) {
                mgs4::motion_trace::NotePalette(view.palette, view.jointCount, "strip", producer);
            });
        }

        if (Frozen(config::Settings::Solver::ClothProducer))
            return;

        // Cloth has to advance at the rate of whatever moves its anchor points,
        // not at the frame rate. During a cutscene the animation driving those
        // anchors is gated to 60 Hz, so simulating cloth at the full frame rate
        // takes several steps against anchors that have not moved and then
        // lurches when they jump. That is visible as garments flapping and
        // rippling in cutscenes while behaving correctly in gameplay.
        //
        // Gating cloth here is not the same mistake as gating it in gameplay.
        // There it put cloth out of step with everything around it; here it puts
        // cloth in step with the only thing that actually drives it.
        const bool followCutscene =
            config::Get().clothFollowsCutscene && mgs4::IsCutsceneAdvancing();

        if (followCutscene)
        {
            const bool hold = producer && StripPoseHoldEnabled();
            if (!IsNativeTick())
            {
                g_producerGated.fetch_add(1, std::memory_order_relaxed);
                if (hold)
                    HoldStripPoses(producer);
                if (producer && g_clothTransformPublish)
                    g_clothTransformPublish(producer);
                return;
            }

            if (hold)
                BeginStripSolve(producer);

            const bool previous = t_inClothProducer;
            const bool previousClock = t_clothOnCutsceneClock;
            t_inClothProducer = true;
            t_clothOnCutsceneClock = true;
            g_clothProducerUpdate.unsafe_call(producer, updateArgument, updateType);
            t_clothOnCutsceneClock = previousClock;
            t_inClothProducer = previous;

            // A producer that solves in place has landed by now. One that hands
            // the solve to a worker is captured when the worker returns: its
            // palette may still be being written at this point.
            if (hold && producer[kProducerQueuedFlag] == 0)
            {
                std::lock_guard<std::mutex> guard(g_poseMutex);
                CompleteStripSolve(producer);
            }
            return;
        }

        // Delta mode never skips: the solver runs every frame and the shared
        // task timing hook feeds it the real frame delta.
        if (config::Get().clothMode == config::Settings::ClothMode::Delta)
        {
            const bool previous = t_inClothProducer;
            t_inClothProducer = true;
            g_clothProducerUpdate.unsafe_call(producer, updateArgument, updateType);
            t_inClothProducer = previous;
            return;
        }

        if (IsNativeTick())
        {
            const bool hold = producer && StripPoseHoldEnabled();
            if (hold)
                BeginStripSolve(producer);
            const bool previous = t_inClothProducer;
            t_inClothProducer = true;
            g_clothProducerUpdate.unsafe_call(producer, updateArgument, updateType);
            t_inClothProducer = previous;
            if (hold && producer[kProducerQueuedFlag] == 0)
            {
                std::lock_guard<std::mutex> guard(g_poseMutex);
                CompleteStripSolve(producer);
            }
            return;
        }

        // Skipped frame: publish the transform the last simulated frame produced
        // so the renderer draws something current-looking, without advancing the
        // solver.
        g_producerGated.fetch_add(1, std::memory_order_relaxed);
        if (producer && StripPoseHoldEnabled())
            HoldStripPoses(producer);
        if (config::Get().clothPublishOnSkip && producer && g_clothTransformPublish)
            g_clothTransformPublish(producer);
    }
} // namespace

bool mgs4::InstallClothTiming()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid())
    {
        logging::Error("cloth: the frame timing globals are unavailable");
        return false;
    }

    g_frameDeltaSeconds = timing.frameDeltaSeconds;
    g_frameTickDelta60 = timing.tickDelta60;

    const module_info::Section& text = module_info::Text();

    struct Target
    {
        const char* name;
        const char* signature;
        uint8_t* address;
    };

    Target targets[] = {
        {"spursTaskTiming", kSpursTaskTimingSignature, nullptr},
        {"clothManagerUpdate", kClothManagerUpdateSignature, nullptr},
        {"clothProducerUpdate", kClothProducerUpdateSignature, nullptr},
        {"clothTransformPublish", kClothTransformPublishSignature, nullptr},
        {"hairSimulationUpdate", kHairSimulationUpdateSignature, nullptr},
    };

    for (Target& target : targets)
    {
        const size_t matches = memory::CountMatches(text, target.signature);
        if (matches != 1)
        {
            logging::Error("cloth: {} matched {} times, expected 1", target.name, matches);
            return false;
        }
        target.address = memory::Scan(text, target.signature);
        logging::Address(target.name, reinterpret_cast<uintptr_t>(target.address));
    }

    g_clothTransformPublish = reinterpret_cast<ClothTransformPublishFn>(targets[3].address);

    g_spursTaskTiming =
        safetyhook::create_inline(targets[0].address, reinterpret_cast<void*>(&SpursTaskTimingHook));
    g_clothManagerUpdate = safetyhook::create_inline(
        targets[1].address, reinterpret_cast<void*>(&ClothManagerUpdateHook));
    g_clothProducerUpdate = safetyhook::create_inline(
        targets[2].address, reinterpret_cast<void*>(&ClothProducerUpdateHook));
    g_hairSimulationUpdate = safetyhook::create_inline(
        targets[4].address, reinterpret_cast<void*>(&HairSimulationUpdateHook));

    if (!g_spursTaskTiming || !g_clothManagerUpdate || !g_clothProducerUpdate ||
        !g_hairSimulationUpdate)
    {
        logging::Error("cloth: one or more hooks failed to install");
        g_spursTaskTiming = {};
        g_clothManagerUpdate = {};
        g_clothProducerUpdate = {};
        g_hairSimulationUpdate = {};
        g_clothTransformPublish = nullptr;
        return false;
    }

    logging::Info("cloth: task timing and cloth gating installed");

    if (!InstallDirectCloth(targets[0].address))
        logging::Error("cloth: the direct cloth solver will run four times too fast at 240");

    if (uint8_t* other =
            codescan::FindUnique("cloth", "otherClothOwner", kOtherClothOwnerSignature))
    {
        g_otherClothOwner =
            safetyhook::create_inline(other, reinterpret_cast<void*>(&OtherClothOwnerHook));
    }

    if (uint8_t* solver =
            codescan::FindUnique("cloth", "otherClothSolver", kOtherClothSolverSignature))
    {
        uint8_t* tail =
            codescan::FindOnceIn(solver, kOtherClothSolverWindow, kOtherClothPublishTail);
        if (tail)
        {
            // The publish call is the second E8 of the tail, 14 bytes in.
            uint8_t* call = tail + 14;
            int32_t displacement = 0;
            std::memcpy(&displacement, call + 1, sizeof(displacement));
            uint8_t* publish = call + 5 + displacement;

            // And it has to be the tip publisher: it opens by loading the
            // binding count and bindings from the cloth.
            if (call[0] == 0xE8 &&
                codescan::CountIn(publish, 0x40, kOtherClothPublishEntry) == 1)
            {
                g_otherClothPublish = reinterpret_cast<OtherClothPublishFn>(publish);
                logging::Address("otherClothPublish", reinterpret_cast<uintptr_t>(publish));
                g_otherClothSolver = safetyhook::create_inline(
                    solver, reinterpret_cast<void*>(&OtherClothSolverHook));
            }
            else
            {
                logging::Error("cloth: the second solver's publish call is not where expected");
            }
        }
    }
    if (g_otherClothSolver && g_otherClothOwner)
        logging::Info("cloth: the second cloth solver runs on 60 Hz ticks, republished between");
    else
        logging::Error("cloth: the second cloth solver keeps per-frame timing");

    if (uint8_t* job = codescan::FindUnique("cloth", "hairJobWorker", kHairJobWorkerSignature))
    {
        g_hairJobWorker =
            safetyhook::create_inline(job, reinterpret_cast<void*>(&HairJobWorkerHook));
    }
    if (g_hairJobWorker)
        logging::Info("cloth: hair runs on 60 Hz ticks with its pose held in between");
    else
        logging::Error("cloth: hair pose hold unavailable; hair keeps per-frame timing");

    if (uint8_t* stepSeconds = codescan::FindUnique("cloth", "stepSeconds", kStepSecondsSignature))
    {
        g_stepSeconds =
            safetyhook::create_inline(stepSeconds, reinterpret_cast<void*>(&StepSecondsHook));
    }

    uint8_t* worker = codescan::FindUnique("cloth", "stripClothWorker", kStripWorkerSignature);
    if (worker && codescan::CountIn(worker, kStripWorkerWindow, kWorkerPaletteLoad) != 1)
    {
        logging::Error("cloth: the strip cloth worker does not have the expected shape");
        worker = nullptr;
    }
    if (worker)
    {
        g_stripWorker =
            safetyhook::create_inline(worker, reinterpret_cast<void*>(&StripWorkerHook));
    }
    if (g_stripWorker)
        logging::Info("cloth: strip cloth poses held between 60 Hz solves");
    else
        logging::Error("cloth: strip cloth will flicker between solves while gated");

    return true;
}

void mgs4::LogClothCounters(double intervalSeconds)
{
    // Rates, not running totals. What matters when diagnosing a scene is how
    // often each system ran per second, because a system that disagrees with
    // the frame rate is the one out of step with everything else.
    static uint64_t lastProducer = 0, lastGated = 0, lastHair = 0, lastSubstituted = 0;

    const uint64_t producer = g_producerCalls.load(std::memory_order_relaxed);
    const uint64_t gated = g_producerGated.load(std::memory_order_relaxed);
    const uint64_t hair = g_hairCalls.load(std::memory_order_relaxed);
    const uint64_t substituted = g_stepsSubstituted.load(std::memory_order_relaxed);

    const auto rate = [intervalSeconds](uint64_t now, uint64_t& last) {
        const double per = intervalSeconds > 0.0
                               ? static_cast<double>(now - last) / intervalSeconds
                               : 0.0;
        last = now;
        return per;
    };

    {
        std::string line;
        for (CallerSlot& slot : g_callers)
        {
            const uintptr_t rva = slot.rva.load(std::memory_order_relaxed);
            if (!rva)
                continue;
            const double perSecond = rate(slot.calls.load(std::memory_order_relaxed), slot.last);
            if (perSecond <= 0.0)
                continue;
            const uint32_t limit = slot.maxSteps.load(std::memory_order_relaxed);
            line += limit == 0xFFFF
                        ? std::format(" {:#x}={:.0f}/s(seconds)", rva + 0x140000000ull, perSecond)
                        : std::format(" {:#x}={:.0f}/s(max {})", rva + 0x140000000ull, perSecond,
                                      limit);
        }
        if (!line.empty())
            logging::Info("survey: task timing callers:{}", line);
    }

    static uint64_t lastOther = 0, lastOtherHeld = 0;
    const double otherRate = rate(g_otherClothCalls.load(std::memory_order_relaxed), lastOther);
    const double otherHeldRate =
        rate(g_otherClothHeld.load(std::memory_order_relaxed), lastOtherHeld);
        {
            std::lock_guard<std::mutex> guard(g_otherClothMutex);
            for (SolverCall& call : g_solverCalls)
            {
                logging::Info("survey: second solver called from {:#x} cloth {} palette {}: {:.0f}/s",
                              call.caller + 0x140000000ull, static_cast<const void*>(call.cloth),
                              call.palette, call.calls / intervalSeconds);
            }
            g_solverCalls.clear();
            for (const auto& [cloth, buffer] : g_otherClothBuffer)
            {
                logging::Info("survey: other cloth {} palette {} buffers {} {} last {}",
                              static_cast<const void*>(cloth),
                              *reinterpret_cast<void* const*>(cloth + kOtherClothRoot),
                              *reinterpret_cast<void* const*>(cloth + kOtherClothBuffers),
                              *reinterpret_cast<void* const*>(cloth + kOtherClothBuffers + 8),
                              buffer);
            }
        }
    if (otherRate > 0.0)
        logging::Info("survey: other cloth owner {:.0f}/s (republished {:.0f}/s, untouched {}; "
                      "missed: no cloth {}, no step {}, buffer {})",
                      otherRate, otherHeldRate, g_otherClothUntouched.exchange(0),
                      g_otherMissNoCloth.exchange(0),
                      g_otherMissNoStep.exchange(0), g_otherMissBuffer.exchange(0));

    const double producerRate = rate(producer, lastProducer);
    const double gatedRate = rate(gated, lastGated);
    static uint64_t lastHairGated = 0;
    const double hairRate = rate(hair, lastHair);
    const double hairGatedRate = rate(g_hairGated.load(std::memory_order_relaxed), lastHairGated);
    const double substitutedRate = rate(substituted, lastSubstituted);

    const float delta = g_frameDeltaSeconds ? *g_frameDeltaSeconds : 0.0f;
    const double fps = delta > 0.0f ? 1.0 / delta : 0.0;

    static uint64_t lastDirect = 0, lastDirectHeld = 0;
    const double directRate = rate(g_directCalls.load(std::memory_order_relaxed), lastDirect);
    const double directHeldRate =
        rate(g_directHeld.load(std::memory_order_relaxed), lastDirectHeld);
    static uint64_t lastRestored = 0, lastCaptured = 0;
    const double restoredRate = rate(g_tipsRestored.load(std::memory_order_relaxed), lastRestored);
    const double capturedRate = rate(g_solvesCaptured.load(std::memory_order_relaxed), lastCaptured);
    if (restoredRate > 0.0 || capturedRate > 0.0)
    {
        logging::Info("survey: strip poses captured {:.0f}/s, tips held {:.0f}/s", capturedRate,
                      restoredRate);
    }
    ForgetStalePoses();

    static uint64_t lastHairHeld = 0, lastHairCaptured = 0;
    const double hairHeldRate = rate(g_hairHeld.load(std::memory_order_relaxed), lastHairHeld);
    const double hairCapturedRate =
        rate(g_hairCaptured.load(std::memory_order_relaxed), lastHairCaptured);
    if (hairHeldRate > 0.0 || hairCapturedRate > 0.0)
    {
        logging::Info("survey: hair poses captured {:.0f}/s, held {:.0f}/s", hairCapturedRate,
                      hairHeldRate);
    }
    {
        std::lock_guard<std::mutex> guard(g_hairPoseMutex);
        for (auto& [hair, diag] : g_hairDiag)
        {
            logging::Info("survey: hair {} sync {} worker {} changed {} same {}",
                          static_cast<const void*>(hair), diag.sync, diag.worker, diag.changed,
                          diag.same);
        }
        g_hairDiag.clear();
    }
    ForgetStaleHairPoses();

    if (directRate > 0.0)
    {
        logging::Info("survey: direct cloth ran {:.0f}/s (held {:.0f}/s)",
                      directRate - directHeldRate, directHeldRate);
    }

    if (producer == 0 && hair == 0)
        return;

    logging::Info("survey: frame {:.0f}/s | cloth {:.0f}/s (gated {:.0f}/s) | "
                  "hair {:.0f}/s (gated {:.0f}/s) | task steps substituted {:.0f}/s",
                  fps, producerRate - gatedRate, gatedRate, hairRate - hairGatedRate,
                  hairGatedRate, substitutedRate);

    std::string counts;
    for (const auto& slot : g_seenChainCounts)
    {
        const uint32_t value = slot.load(std::memory_order_relaxed);
        if (value == 0)
            break;
        if (!counts.empty())
            counts += ", ";
        counts += std::to_string(value);
    }
    if (!counts.empty())
    {
        logging::Info("survey: hair chain counts present: {} (fixed step applied to {})", counts,
                      config::Get().hairFixedStep
                          ? std::to_string(config::Get().hairFixedStepChainCount)
                          : std::string("none"));
    }

    if (config::Get().dumpHairInstance)
    {
        const size_t size = g_hairSnapshotSize.load(std::memory_order_acquire);
        if (size >= sizeof(float))
        {
            // Overwritten each survey rather than appended: the point is to
            // capture one run's shape and compare it against another run's,
            // not to build a history.
            std::ofstream out(config::Directory() / "logs" / "hair-instance.txt");
            if (out)
            {
                out << "# hair instance window, " << size << " bytes\n";
                for (size_t offset = 0; offset + sizeof(float) <= size;
                     offset += sizeof(float))
                {
                    float value = 0.0f;
                    std::memcpy(&value, g_hairSnapshot + offset, sizeof(value));

                    uint32_t raw = 0;
                    std::memcpy(&raw, g_hairSnapshot + offset, sizeof(raw));

                    char line[96];
                    std::snprintf(line, sizeof(line), "0x%03zx  %14.6f  0x%08x\n", offset,
                                  static_cast<double>(value), raw);
                    out << line;
                }
                logging::Info("survey: hair instance window written, {} bytes", size);
            }
        }
    }

    // Per instance, what the solver was proposed versus what it was handed.
    // Run the same scene at 60 and at 240 and compare: whatever differs is the
    // cause, and whatever matches is not.
    static uint64_t lastHairInstanceCalls[kMaxChainCounts] = {};
    for (size_t i = 0; i < kMaxChainCounts; ++i)
    {
        const uint32_t chains = g_hairSteps[i].chains.load(std::memory_order_relaxed);
        if (chains == 0)
            break;

        const uint64_t calls = g_hairSteps[i].calls.load(std::memory_order_relaxed);
        const double rate = intervalSeconds > 0.0
                                ? static_cast<double>(calls - lastHairInstanceCalls[i]) /
                                      intervalSeconds
                                : 0.0;
        lastHairInstanceCalls[i] = calls;

        logging::Info("survey: hair chains {} {:.0f}/s, step {:.6f} -> {:.6f}, "
                      "substeps {} -> {}",
                      chains, rate,
                      g_hairSteps[i].stockStep.load(std::memory_order_relaxed),
                      g_hairSteps[i].appliedStep.load(std::memory_order_relaxed),
                      g_hairSteps[i].stockCount.load(std::memory_order_relaxed),
                      g_hairSteps[i].appliedCount.load(std::memory_order_relaxed));
    }
}

void mgs4::EnterJacketScope(bool active)
{
    t_inJacket = active;
}
