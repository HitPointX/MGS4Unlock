#pragma once

namespace mgs4
{
    // Gates cutscene ("polygon demo") playback to the engine's native 60 Hz
    // tick, so it plays at the right speed while the game keeps rendering at
    // the selected framerate. Commands sent to the cutscene on gated frames,
    // the pause clock and timeline resets are carried across the gate rather
    // than dropped. Requires frame_timing::Resolve to have succeeded.
    bool InstallCutsceneTimingFix();

    // Installs observation-only hooks on the other two cloth solvers (the
    // direct-jacket and hair paths). These do not change behaviour: they call
    // the original and report which instances each solver is handling, so a
    // given garment can be matched to the solver that actually drives it
    // instead of being guessed at.
    bool InstallClothDiagnostics();

    // Reports how often the cutscene update ran versus was gated out. At 120 fps
    // roughly half of the calls should be gated; at 60 fps, none.
    void LogTimingCounters(double intervalSeconds);

    // True while cutscene playback is actively advancing. Cutscenes are gated
    // to 60 Hz, so anything anchored to cutscene animation has to run at that
    // rate too rather than at the frame rate.
    bool IsCutsceneAdvancing();
} // namespace mgs4
