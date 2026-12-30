#pragma once

namespace mgs4
{
    // Runs the Signal Interceptor's text display at its stock speed above 60 fps.
    //
    // The display types a station name out one character every 8 calls and
    // scrolls the list every 60 calls, with no frame time involved. Its update
    // is now only run on native 60 Hz frames.
    //
    // Requires frame_timing::Resolve to have succeeded.
    bool InstallInterceptorTiming();

    void LogInterceptorCounters(double intervalSeconds);
} // namespace mgs4
