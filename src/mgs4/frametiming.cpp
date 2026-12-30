#include "mgs4/frametiming.h"

#include <cstring>

#include "core/codescan.h"
#include "core/log.h"
#include "core/memory.h"

// How each field is found, and what it is checked against.
//
//   base           The cutscene update loads the struct with lea r15,[rip+d]
//                  near its start.
//   tickDelta60    The same function reads the 60 Hz tick through that
//                  register: mov rax,r15 then mov eax,[rax+disp8].
//   rawTickDelta300  The next field along in the same block.
//   frameDeltaSeconds  The time-block getter returns one of two blocks, and
//                  the second is the one gameplay reads. Its first field is the
//                  frame delta.
//   tickDelta300   The blocks share a layout, so the 300 Hz tick sits at the
//                  same displacement in the getter's block as the raw tick does
//                  in the first.
//
// The frame-time update then has to store to both the 60 Hz tick and the frame
// delta, or nothing here is trusted. That is an independent check: it comes
// from the function that writes the fields rather than the ones that read
// them, so a wrong guess at any step above fails it.

namespace
{
    // The cutscene ("polygon demo") update. Derived from the 2026-10-27 build.
    constexpr const char* kCutsceneUpdateSignature =
        "48 89 5C 24 20 55 56 57 41 54 41 57 48 83 EC 30 48";

    // Converts the high-resolution clock into the frame timing struct each
    // frame. Derived from the 2026-10-27 build.
    constexpr const char* kFrameTimeUpdateSignature =
        "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 83 3D";

    // Returns one of two time blocks depending on a mode check. Written out in
    // full: it is short, and every byte that is not an operand is part of its
    // shape.
    constexpr const char* kTimeBlockGetterSignature =
        "48 83 EC 28 E8 ?? ?? ?? ?? 85 C0 48 8D 05 ?? ?? ?? ?? 75 07 48 8D 05 ?? ?? ?? ?? "
        "48 83 C4 28 C3";

    // Offsets within the getter: the second lea's disp32 and its end.
    constexpr ptrdiff_t kGetterSecondLeaDisp = 0x17;
    constexpr ptrdiff_t kGetterSecondLeaEnd = 0x1B;

    // How far into each function to look. Generous on purpose: the patterns
    // searched for are specific enough that running into the next function
    // cannot produce a false match.
    constexpr size_t kCutscenePrologueWindow = 0x40;
    constexpr size_t kCutsceneBodyWindow = 0x100;
    constexpr size_t kFrameTimeUpdateWindow = 0x600;

    // A time block is a handful of fields. Anything outside this is not the
    // struct we think it is.
    constexpr ptrdiff_t kMaximumBlockSize = 0x40;

    mgs4::frame_timing::Layout g_layout{};
    bool g_attempted = false;

    bool ResolveInto(mgs4::frame_timing::Layout& out)
    {
        mgs4::frame_timing::Layout layout{};

        layout.cutsceneUpdate =
            codescan::FindUnique("frame timing", "polygonDemoUpdate", kCutsceneUpdateSignature);
        layout.frameTimeUpdate =
            codescan::FindUnique("frame timing", "frameTimeUpdate", kFrameTimeUpdateSignature);
        layout.timeBlockGetter =
            codescan::FindUnique("frame timing", "frameTimeBlockGetter", kTimeBlockGetterSignature);
        if (!layout.cutsceneUpdate || !layout.frameTimeUpdate || !layout.timeBlockGetter)
            return false;

        // lea r15, [rip + disp32]
        uint8_t* lea =
            codescan::FindOnceIn(layout.cutsceneUpdate, kCutscenePrologueWindow, "4C 8D 3D");
        if (!lea)
        {
            logging::Error("frame timing: no single lea r15,[rip+d] at the start of the cutscene update");
            return false;
        }
        layout.base = memory::ResolveRipRelative(lea + 3, lea + 7);

        // mov rax, r15 ; mov eax, [rax + disp8]
        uint8_t* tickRead =
            codescan::FindOnceIn(layout.cutsceneUpdate, kCutsceneBodyWindow, "49 8B C7 8B 40");
        if (!tickRead)
        {
            logging::Error("frame timing: the cutscene update's 60 Hz tick read was not found");
            return false;
        }
        const ptrdiff_t tickOffset = tickRead[5];

        // The getter's second block is the gameplay one.
        layout.frameDeltaSeconds = reinterpret_cast<float*>(memory::ResolveRipRelative(
            layout.timeBlockGetter + kGetterSecondLeaDisp,
            layout.timeBlockGetter + kGetterSecondLeaEnd));

        const ptrdiff_t blockSize =
            reinterpret_cast<uint8_t*>(layout.frameDeltaSeconds) - layout.base;
        if (blockSize <= tickOffset + 4 || blockSize > kMaximumBlockSize || blockSize % 8 != 0)
        {
            logging::Error("frame timing: implausible layout, tick at +{:#x} but frame delta at +{:#x}",
                           tickOffset, blockSize);
            return false;
        }

        layout.tickDelta60 = reinterpret_cast<int32_t*>(layout.base + tickOffset);
        layout.rawTickDelta300 = reinterpret_cast<int32_t*>(layout.base + tickOffset + 4);
        layout.tickDelta300InBlock = tickOffset + 4;
        layout.tickDelta300 = reinterpret_cast<int32_t*>(
            reinterpret_cast<uint8_t*>(layout.frameDeltaSeconds) + layout.tickDelta300InBlock);

        // The independent check, from the writer's side.
        const bool writesTick = codescan::StoresTo(layout.frameTimeUpdate, kFrameTimeUpdateWindow,
                                                   layout.tickDelta60);
        const bool writesDelta = codescan::StoresTo(layout.frameTimeUpdate, kFrameTimeUpdateWindow,
                                                    layout.frameDeltaSeconds);
        const bool writesTick300 = codescan::StoresTo(
            layout.frameTimeUpdate, kFrameTimeUpdateWindow, layout.tickDelta300);
        if (!writesTick || !writesDelta || !writesTick300)
        {
            logging::Error("frame timing: the frame-time update does not write the fields resolved "
                           "for it (60 Hz tick {}, frame delta {}, 300 Hz tick {}); refusing them",
                           writesTick, writesDelta, writesTick300);
            return false;
        }

        out = layout;
        return true;
    }
} // namespace

bool mgs4::frame_timing::Resolve()
{
    if (g_attempted)
        return g_layout.valid();
    g_attempted = true;

    if (!ResolveInto(g_layout))
    {
        g_layout = {};
        return false;
    }

    logging::Address("frameTimingStruct", reinterpret_cast<uintptr_t>(g_layout.base));
    logging::Address("frameTickDelta60", reinterpret_cast<uintptr_t>(g_layout.tickDelta60));
    logging::Address("frameDeltaSeconds", reinterpret_cast<uintptr_t>(g_layout.frameDeltaSeconds));
    logging::Address("frameTickDelta300", reinterpret_cast<uintptr_t>(g_layout.tickDelta300));
    logging::Info("frame timing: 60 Hz tick at +{:#x}, frame delta at +{:#x}, 300 Hz tick at +{:#x}",
                  reinterpret_cast<uint8_t*>(g_layout.tickDelta60) - g_layout.base,
                  reinterpret_cast<uint8_t*>(g_layout.frameDeltaSeconds) - g_layout.base,
                  reinterpret_cast<uint8_t*>(g_layout.tickDelta300) - g_layout.base);
    return true;
}

const mgs4::frame_timing::Layout& mgs4::frame_timing::Get()
{
    return g_layout;
}
