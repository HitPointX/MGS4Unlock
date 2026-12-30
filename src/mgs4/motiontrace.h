#pragma once

#include <cstdint>

// Diagnostics for finding whatever moves a bone too often.
//
// Two stages, both driven from the ini while the game runs:
//
// MotionTrace = true: every frame, look at the translation of every bone in
// every palette the cloth and hair hooks have seen, and count how often each
// bone reverses direction. A bone being pushed every frame instead of every
// 60 Hz tick never settles and reverses far more often than its neighbours.
// The worst ones are logged with the address of their matrix.
//
// WatchAddress = <hex>: a hardware write watchpoint on that address in every
// game thread. Each write is attributed to the instruction that made it, and
// the writers are logged by rate.
namespace mgs4::motion_trace
{
    // Called by the hooks that know a palette: pointer to the first 64-byte
    // matrix, and how many there are.
    void NotePalette(const void* palette, int32_t count, const char* kind, const void* owner);

    // Once per rendered frame.
    void OnFrame();

    // Once per survey interval, from the survey thread.
    void Log(double intervalSeconds);

    bool Install();
} // namespace mgs4::motion_trace
