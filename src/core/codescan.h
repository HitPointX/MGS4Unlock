#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace codescan
{
    // Resolves a signature that must match exactly once across .text. Logs and
    // returns null otherwise: an ambiguous match is treated the same as a
    // missing one, because hooking the wrong function is worse than hooking
    // none. The name is used for both the log line and the address record.
    uint8_t* FindUnique(std::string_view module, std::string_view name, std::string_view signature);

    // Finds a pattern within [begin, begin + length) that must occur exactly
    // once there. Returns null on no match or more than one. Used to locate an
    // instruction inside a function already found by signature, so that a
    // layout change shows up as a refusal instead of a misread.
    uint8_t* FindOnceIn(uint8_t* begin, size_t length, std::string_view pattern);

    // Counts how many times a pattern occurs within [begin, begin + length).
    size_t CountIn(const uint8_t* begin, size_t length, std::string_view pattern);

    // True if the code in [begin, begin + length) contains a RIP-relative store
    // of a general purpose or SSE register to `target`. Used as a structural
    // check that a function found by signature really is the one that writes a
    // given global, rather than merely one with a similar prologue.
    bool StoresTo(const uint8_t* begin, size_t length, const void* target);

    // Reads the float a RIP-relative operand points at. `displacement` is the
    // disp32 field and `instructionEnd` the address of the next instruction.
    float ReadRipFloat(const uint8_t* displacement, const uint8_t* instructionEnd);
} // namespace codescan
