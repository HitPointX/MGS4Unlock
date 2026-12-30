#pragma once

#include <array>
#include <cstddef>
#include <filesystem>

namespace config
{
    // The menu's own list capacity is 30 entries, so this is a self-imposed
    // limit rather than an engine one.
    inline constexpr size_t kMaxPickerValues = 8;

    struct Settings
    {
        // The rates the in-game picker should offer, replacing the stock
        // 30/40/60. The menu formats its labels from these integers, so this is
        // literally what the player sees. More than three is supported: the
        // engine's hardcoded option count is patched to match however many are
        // listed. Kept sorted so the menu reads in ascending order.
        std::array<int, kMaxPickerValues> pickerValues{30, 60, 120, 240};
        size_t pickerValueCount = 4;

        // Framerate to hand the engine at startup. 0 means follow whatever the
        // player last chose in the in-game menu, which the game saves but never
        // reads back into its target-framerate path.
        int targetFramerate = 0;

        // Master switch for the picker patch.
        bool patchPicker = true;

        // Gates cutscene playback to the engine's native 60 Hz tick. Without
        // this, cutscenes play at double speed above 60 fps.
        bool gateCutscenes = true;

        // Normalises the player camera above 60 fps: stick turning, the
        // look-around offset, leaning and auto-follow. Read live, so it can be
        // toggled from the ini while the game runs.
        bool fixCameraTurnRate = true;

        // Rewrites the timers that convert the 300 Hz tick to 60 Hz units by
        // integer division, which rounds every frame to zero above 60 fps.
        // Applied once at startup; a change needs a relaunch.
        bool fixActionTimers = true;

        // Advances button-mash press history only on native 60 Hz frames, so
        // its window covers the time it does at 60 fps. Read live.
        bool gateMashInput = true;

        // Corrects character movement and animation speed above 60 fps, by
        // carrying the fractional part of the 300 Hz character tick between
        // frames instead of discarding it.
        bool fixCharacterTiming = true;

        // Corrects cloth timing above 60 fps. Covers the shared simulation
        // task timing as well as the cloth solver itself: gating the solver
        // alone leaves cloth and the rest of the pipeline on different clocks.
        bool gateCloth = true;

        // How cloth itself is kept at the right rate once the shared task
        // timing is corrected. Two genuinely different approaches:
        //
        //   Gate  - cloth keeps its native fixed step and the solver is run
        //           only on native 60 Hz frames. Preserves the exact solver
        //           behaviour it was tuned for, but means cloth state is only
        //           refreshed on some frames.
        //   Delta - cloth is treated like any other task and simulated every
        //           frame with the real frame delta. Nothing is ever skipped,
        //           at the cost of feeding a stiff solver a step it was not
        //           tuned for.
        //
        // Delta is the default, and is what actually works here. Gating cloth
        // produced a doubled, semi-transparent copy of the garment through
        // every variation of what a skipped frame did; simulating every frame
        // with the real delta has none of that and looks correct at 120 and
        // 240. Gate is kept only for comparison.
        enum class ClothMode
        {
            Gate,
            Delta,
        };
        ClothMode clothMode = ClothMode::Delta;

        // While a cutscene is playing, run cloth at the cutscene's rate rather
        // than the frame rate. Cutscene playback is gated to 60 Hz, so the
        // animation moving a garment's anchor points advances at 60 Hz while
        // cloth simulated at the frame rate takes several steps against anchors
        // that have not moved. That is what makes garments flap and ripple in
        // cutscenes while behaving correctly in gameplay.
        bool clothFollowsCutscene = true;

        // How the direct cloth solver is timed. Its owner asks the task timing
        // for a step with no substep limit, and that never reports less than
        // one 60 Hz tick, so stock it moves four times too fast at 240.
        //
        //   Gate  - run it on native 60 Hz ticks only. On the frames between,
        //           its owner still runs with simulation skipped, and its bones
        //           and transform are republished from the last step, which is
        //           what the solver's own tail does.
        //   Delta - run it every frame with the real frame time.
        //   Stock - leave it as shipped.
        //
        // Read live.
        enum class DirectClothTiming
        {
            Gate,
            Delta,
            Stock,
        };
        DirectClothTiming directClothTiming = DirectClothTiming::Gate;

        // Give hair and chain instances other than the fixed-step one the real
        // frame time. Stock they advance one whole 60 Hz tick per frame. Read
        // live.
        bool hairFollowsFrameTime = true;

        // Hold the fixed-step hair instance (Snake's bandana) to the cutscene's
        // 60 Hz rate during cutscenes, as other hair is. Off by default: a
        // bandana updated at 60 Hz trails a head that moves every frame, which
        // it does whenever a character rides a moving vehicle. Read live.
        bool bandanaFollowsCutscene = false;

        // Hold other hair and chain instances to the cutscene's 60 Hz rate
        // during cutscenes. Off by default: on the frames a hair solver does
        // not run, the animation's rest pose shows through, and the hair
        // flickers. Run every frame on the real frame time, it cannot. Read
        // live.
        bool hairFollowsCutscene = false;

        // On frames where strip cloth is gated, give each bone tip its last
        // simulated pose back, carried along with its anchor. Without this the
        // animation's rest pose shows on those frames and hair, straps and
        // dangling gear flicker. Read live.
        bool clothHoldPose = true;

        // Run hair (Snake's bandana, Otacon's bangs and the like) on native
        // 60 Hz ticks only, and on the frames in between give it its last
        // simulated pose back, carried along with the head. When off, hair
        // uses the per-frame settings above. Read live.
        bool hairHoldPose = true;

        // Give the second resident cloth owner (Naomi's hair, among others)
        // the real frame time as one step instead of a whole tick every frame.
        // Read live.
        bool otherClothFollowsFrameTime = true;

        // Run that solver on native 60 Hz ticks instead, republishing its last
        // step on the frames in between. Takes precedence over the setting
        // above. Read live.
        bool otherClothOnTicks = true;

        // Diagnostic: the address (as in the survey's task timing callers line)
        // of one caller to hand the real frame time as a single step. 0 is off.
        // Read live.
        uintptr_t probeTaskCaller = 0;

        // Diagnostic: track every bone the cloth and hair hooks can see and log
        // the ones that keep reversing direction. Read live.
        bool motionTrace = false;

        // Diagnostic: hardware write watchpoint on this address (hex), with the
        // writing instructions logged by rate. 0 is off. Read live.
        uintptr_t watchAddress = 0;

        // Substitute the real frame delta into the engine's shared simulation
        // task timing, for the tasks that need it.
        //
        // This applies only within cloth solver scope. A blanket version was
        // tried first and was the cause of Snake's coat, the NPC coats and
        // Meryl's earring misbehaving: those solvers already receive a correct
        // per-frame delta and are harmed by adjustment. Disabling it wholesale
        // was equally wrong, because cloth in delta mode depends on it.
        bool substituteTaskTiming = true;

        // Which tasks the substitution applies to.
        //
        //   Cloth - cloth solvers only. Safe, and what is known to work.
        //   All   - every task except those with their own handling, currently
        //           the jacket and hair solvers.
        //
        // All was tried first and appeared to break the jacket and coats. That
        // was really the jacket inheriting cloth's treatment through a nested
        // scope, which is now excluded properly, so All may be safe.
        enum class TaskTimingScope
        {
            Cloth,
            All,
        };
        TaskTimingScope taskTimingScope = TaskTimingScope::Cloth;

        // Leave the jacket solver's stepping to the engine, rather than
        // letting the shared task timing hook substitute a step and force a
        // single substep. Its caller already passes a correct per-frame delta.
        bool excludeJacketFromTaskTiming = true;


        // Give the hair solver a fixed step near 1/60 instead of the real frame
        // delta. Snake's bandana floats up off his head without this, because
        // gravity scales down with the step while the chain constraints keep
        // their stiffness, so the chain never settles.
        bool hairFixedStep = true;

        // Whether the hair solver is held to a single substep. This was applied
        // unconditionally alongside the fixed step. In gameplay it is masked by
        // the solver being called every frame; in a gated cutscene the call rate
        // drops to stock and the clamp is the only thing left that differs from
        // a stock 60 Hz frame.
        bool hairClampSubsteps = true;

        // Dumps a window of the hair instance each survey, for comparing the
        // same scene at two framerates. Diagnostic only, off by default.
        bool dumpHairInstance = false;

        // Gates the global wind update to the native 60 Hz tick. Wind owns its
        // own timeline, so unlike cloth it is correct to gate rather than to
        // rescale. Without this, light geometry takes proportionally more push
        // the higher the framerate.
        bool gateWind = true;

        // Runs the Signal Interceptor's station text on the native 60 Hz tick.
        // Its typing and scrolling are counted in calls. Read live.
        bool gateSignalInterceptor = true;

        // Holds the gravel thrown out by breaking scenery to the native 60 Hz
        // tick. It spawns per call, and at 240 enough of it exhausts an engine
        // buffer pool and crashes the game. Read live.
        bool gateDebris = true;

        // Holds rigid-body physics to the world's own fixed step. A constraint
        // solver run with an undersized step converges differently rather than
        // more finely, which small linked bodies such as pendants show as
        // jitter.
        bool fixPhysicsTiming = true;

        // Diagnostic. Skips one solver's update entirely so whatever stops
        // moving on screen is known to be driven by it. This is the only
        // reliable way to attribute a specific garment or accessory to a
        // solver: every other route is inference.
        enum class Solver
        {
            None,
            ClothManager,
            ClothProducer,
            Hair,
            Jacket,
            Physics,
            Wind,
            OtherCloth,
        };
        Solver freezeSolver = Solver::None;

        // Which hair instance gets the fixed step, identified by its chain
        // count. Only one instance needs it. Applying it to every instance puts
        // the rest on a 60 Hz clock while the frame runs at the real rate, and
        // other characters' hair and jewellery visibly come apart.
        int hairFixedStepChainCount = 17;

        // On frames where the cloth solver is gated, re-publish the transform
        // the last simulated frame produced. Intended to keep the renderer from
        // drawing stale data, but it is also the remaining suspect for the
        // doubled skirt, so it is switchable.
        bool clothPublishOnSkip = true;

        // Observation-only hooks on the remaining cloth solvers, reporting
        // which instances each one handles. Costs nothing but a counter.
        bool clothDiagnostics = true;

        // How often to write the survey line, in seconds. The survey reports
        // each simulation system's rate, which is how a scene with a timing
        // problem is diagnosed: whichever system is not running at the frame
        // rate, or not at the rate of whatever drives it, is the odd one out.
        unsigned surveyIntervalSeconds = 5;

        // Writes the decrypted sections to disk once the DRM stub has run, for
        // offline analysis. Off by default: it costs ~30 MB per launch.
        bool dumpSections = false;

        // How long to wait for the Steam DRM stub to decrypt .text.
        unsigned unpackTimeoutMs = 30000;
    };

    // Reads the ini next to our DLL, writing a commented default file if none
    // exists. Missing or malformed keys keep their defaults.
    void Load(const std::filesystem::path& file);

    // Re-reads the file Load was given. Returns true if it had changed since
    // the last read. Lets a setting be changed while the game runs, which keeps
    // an experiment from costing a relaunch and the scene being tested.
    bool Reload();

    // The directory the ini was loaded from, for writing diagnostics beside it.
    const std::filesystem::path& Directory();

    const Settings& Get();
} // namespace config
