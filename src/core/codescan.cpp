#include "core/codescan.h"

#include <cstring>
#include <span>

#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"

namespace
{
    // RIP-relative operand: modrm.mod == 00 and modrm.rm == 101.
    bool IsRip(uint8_t modrm)
    {
        return (modrm & 0xC7) == 0x05;
    }

    bool IsRex(uint8_t value)
    {
        return (value & 0xF0) == 0x40;
    }

    const uint8_t* Resolve(const uint8_t* displacement, const uint8_t* end)
    {
        int32_t disp = 0;
        std::memcpy(&disp, displacement, sizeof(disp));
        return end + disp;
    }
} // namespace

uint8_t* codescan::FindUnique(std::string_view module, std::string_view name,
                              std::string_view signature)
{
    const module_info::Section& text = module_info::Text();
    const size_t matches = memory::CountMatches(text, signature);
    if (matches != 1)
    {
        logging::Error("{}: the {} signature matched {} times, expected 1", module, name, matches);
        return nullptr;
    }

    uint8_t* found = memory::Scan(text, signature);
    logging::Address(name, reinterpret_cast<uintptr_t>(found));
    return found;
}

size_t codescan::CountIn(const uint8_t* begin, size_t length, std::string_view pattern)
{
    if (!begin || length == 0)
        return 0;

    const memory::Pattern parsed = memory::ParsePattern(pattern);
    const std::span<uint8_t> haystack(const_cast<uint8_t*>(begin), length);

    size_t count = 0;
    while (memory::Scan(haystack, parsed, count) != nullptr)
        ++count;
    return count;
}

uint8_t* codescan::FindOnceIn(uint8_t* begin, size_t length, std::string_view pattern)
{
    if (CountIn(begin, length, pattern) != 1)
        return nullptr;

    return memory::Scan(std::span<uint8_t>(begin, length), memory::ParsePattern(pattern));
}

bool codescan::StoresTo(const uint8_t* begin, size_t length, const void* target)
{
    if (!begin || !target)
        return false;

    const auto* wanted = static_cast<const uint8_t*>(target);

    for (size_t i = 0; i + 6 <= length; ++i)
    {
        const uint8_t* p = begin + i;

        // mov [rip+d32], r32 / r64:  [REX] 89 modrm d32
        {
            const uint8_t* q = IsRex(p[0]) ? p + 1 : p;
            if (q + 6 <= begin + length && q[0] == 0x89 && IsRip(q[1]) &&
                Resolve(q + 2, q + 6) == wanted)
                return true;
        }

        // movss / movsd [rip+d32], xmm:  F3|F2 [REX] 0F 11 modrm d32
        if ((p[0] == 0xF3 || p[0] == 0xF2))
        {
            const uint8_t* q = IsRex(p[1]) ? p + 2 : p + 1;
            if (q + 7 <= begin + length && q[0] == 0x0F && q[1] == 0x11 && IsRip(q[2]) &&
                Resolve(q + 3, q + 7) == wanted)
                return true;
        }
    }

    return false;
}

float codescan::ReadRipFloat(const uint8_t* displacement, const uint8_t* instructionEnd)
{
    float value = 0.0f;
    std::memcpy(&value, Resolve(displacement, instructionEnd), sizeof(value));
    return value;
}
