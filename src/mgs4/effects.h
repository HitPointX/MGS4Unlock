#pragma once

namespace mgs4
{
    // Keeps breaking scenery from exhausting the engine's index buffer pool.
    //
    // A breaking object scatters gravel for its first 0.15 seconds, spawning
    // three effects per call. Each holds one of 1023 pool slots for 6 seconds.
    // The burst is now held to native 60 Hz frames. Separately, a new effect is
    // declined when the pool is nearly full, because the engine writes through
    // slot -1 when it runs out.
    //
    // The burst needs frame_timing::Resolve to have succeeded. The pool guard
    // does not, and is installed either way. Returns false if either is missing.
    bool InstallEffectFixes();

    void LogEffectCounters(double intervalSeconds);
} // namespace mgs4
