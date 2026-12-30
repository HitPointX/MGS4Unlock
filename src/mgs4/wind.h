#pragma once

namespace mgs4
{
    // Gates the global wind update to the engine's native 60 Hz tick.
    //
    // Wind is a force applied to light, unweighted geometry: hair, pendants,
    // loose cloth. The update applies its effect per call with no frame time
    // involved, so above 60 fps the same wind pushes proportionally harder and
    // anything light enough to be moved by it lifts and stays lifted.
    //
    // Takes the 60 Hz tick source the cutscene fix already resolves.
    bool InstallWindTimingFix();

    void LogWindCounters(double intervalSeconds);
} // namespace mgs4
