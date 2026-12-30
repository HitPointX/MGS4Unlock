#pragma once

#include <cstddef>
#include <cstdint>

namespace mgs4::frame_timing
{
    // The engine's frame timing globals, resolved from the code that reads and
    // writes them rather than from fixed offsets.
    //
    // The struct is a run of time blocks. The first block holds the 60 Hz tick
    // count for the frame and the raw 300 Hz tick count; the second, which the
    // engine's time-block getter returns, starts with the frame delta in
    // seconds and holds the 300 Hz tick count everything else consumes. The
    // 2026-10-27 build inserted an 8-byte field into every block, which moved
    // each of these by 8 or 16 bytes. Any offset written down against one
    // build is wrong for the next, so none are.
    struct Layout
    {
        // Functions the fields were resolved from. Also hooked or patched by
        // other modules, so they are exposed rather than scanned for twice.
        uint8_t* cutsceneUpdate = nullptr;
        uint8_t* frameTimeUpdate = nullptr;
        uint8_t* timeBlockGetter = nullptr;

        uint8_t* base = nullptr;
        int32_t* tickDelta60 = nullptr;
        int32_t* rawTickDelta300 = nullptr;
        float* frameDeltaSeconds = nullptr;
        int32_t* tickDelta300 = nullptr;

        // Where the 300 Hz tick sits within the block the getter returns. Code
        // that reads it through the getter does so at this displacement.
        ptrdiff_t tickDelta300InBlock = 0;

        [[nodiscard]] bool valid() const
        {
            return base && tickDelta60 && frameDeltaSeconds && tickDelta300;
        }
    };

    // Resolves everything above. Requires .text to be decrypted. Safe to call
    // more than once; later calls return the first result.
    bool Resolve();

    // The resolved layout. Every pointer is null until Resolve has succeeded.
    const Layout& Get();
} // namespace mgs4::frame_timing
