#pragma once

namespace mgs4
{
    // Normalises the player camera above 60 fps: stick turning, the
    // look-around offset, leaning and auto-follow. Each is stepped once per
    // frame in a way that runs faster the higher the framerate, and each needs
    // its own form of correction; see camera.cpp.
    //
    // Requires frame_timing::Resolve to have succeeded.
    bool InstallCameraTiming();

    void LogCameraCounters(double intervalSeconds);
} // namespace mgs4
