#pragma once

namespace mgs4
{
    // Corrects the timers that count elapsed time in 60 Hz units by dividing
    // the 300 Hz tick count by five.
    //
    // Above 60 fps a frame is fewer than five ticks, so the integer division
    // comes out as zero on every frame and the timer never advances. Anything
    // scripted against one of these timers stops: an enemy that should walk
    // somewhere stands still, a timed sequence never ends. Each conversion is
    // rewritten in place to the exact equivalent that does not round, ten
    // units per tick instead of fifty per five ticks.
    //
    // Requires frame_timing::Resolve to have succeeded.
    bool InstallActionTimerFix();
} // namespace mgs4
