#pragma once

namespace mgs4
{
    // Keeps button-mash sequences at their stock difficulty above 60 fps.
    //
    // A mash prompt records whether the button is held on each call, keeps a
    // fixed number of calls of history, and counts the presses within that
    // window against a threshold. The window is measured in calls rather than
    // time, so at 240 fps it covers a quarter of the time and the same
    // pressing rate falls short of the threshold. The history is now only
    // advanced on native 60 Hz frames; the last result is held in between.
    //
    // Requires frame_timing::Resolve to have succeeded.
    bool InstallMashTiming();

    void LogMashCounters(double intervalSeconds);
} // namespace mgs4
