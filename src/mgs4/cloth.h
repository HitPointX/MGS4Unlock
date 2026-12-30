#pragma once

namespace mgs4
{
    // Installs the coordinated cloth timing fix.
    //
    // Cloth cannot be corrected by gating the solver alone. The engine times all
    // simulation work through one shared function, so gating cloth while leaving
    // that function untouched leaves cloth and the rest of the pipeline running
    // on different clocks, which shows on screen as two overlapping layers of
    // the same garment. See cloth.cpp for the full reasoning.
    //
    // Requires frame_timing::Resolve to have succeeded.
    bool InstallClothTiming();

    void LogClothCounters(double intervalSeconds);

    // Marks a scope as jacket solver work, so the shared task timing hook
    // leaves its stepping alone the way it does for cloth.
    void EnterJacketScope(bool active);
} // namespace mgs4
