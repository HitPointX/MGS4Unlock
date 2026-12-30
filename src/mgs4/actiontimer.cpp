#include "mgs4/actiontimer.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>

#include "core/log.h"
#include "core/memory.h"
#include "core/module.h"
#include "mgs4/frametiming.h"

// The conversion, as the compiler emitted it:
//
//     mov   eax, 0x66666667      ; magic reciprocal of 5
//     imul  src                  ; edx:eax = src * magic
//     sar   edx, 1               ; edx = src / 5, rounded down
//     mov   eax, edx             ; round toward zero
//     shr   eax, 31              ; for a negative src
//     add   edx, eax             ;
//     imul  dest, edx, 50        ; 60 Hz ticks to timer units
//
// where src was loaded from the 300 Hz tick through the time-block getter. At
// 120 fps src is 2 or 3 and at 240 it is 1 or 2, so src / 5 is always zero.
//
// The exact equivalent without the rounding is src * 10. The rewrite leaves
// every register the original leaves behind as it was, so code after the site
// cannot tell the difference except in the one value that was wrong:
//
//   dest is edx:  edx = src * 10, eax = 0 (as before, for src >= 0)
//                 head:  imul edx, src, 10
//                 tail:  xor eax, eax
//                 final: test edx, edx
//
//   otherwise:    dest = src * 10, edx = src / 5 (as before)
//                 head:  mov edx, src ; imul dest, src, 10
//                 tail:  imul edx, edx, 0x3334 ; shr edx, 16
//                 final: test dest, dest
//
// When dest is eax the original's eax is the product, as in the rewrite. When
// it is any other register the original leaves eax zero and the rewrite does
// not, so such a site is accepted only if an instruction scheduled before the
// final multiply overwrites rax, which makes the difference unobservable.
//
// (src * 0x3334) >> 16 equals src / 5 for every src below 16384; a frame is
// capped at 100 ms, which is 30 ticks. The final test leaves CF and OF clear,
// as the original multiply did. The product is formed in the head, before any
// instruction the compiler scheduled into the middle of the sequence, because
// some of those overwrite src.
//
// Tick counts are never negative, so the rounding toward zero that is dropped
// never applied.

namespace
{
    constexpr std::array<uint8_t, 5> kMagic = {0xB8, 0x67, 0x66, 0x66, 0x66};
    constexpr std::array<uint8_t, 2> kSar = {0xD1, 0xFA};
    constexpr std::array<uint8_t, 7> kRound = {0x8B, 0xC2, 0xC1, 0xE8, 0x1F, 0x03, 0xD0};
    constexpr size_t kTailLength = kSar.size() + kRound.size();
    constexpr uint8_t kTimerScale = 50;

    // How far back from the magic the getter call may be.
    constexpr size_t kSourceWindow = 32;

    constexpr uint8_t kNop = 0x90;

    constexpr int kRax = 0;
    constexpr int kRdx = 2;
    constexpr int kRsp = 4;

    // One instruction the compiler interleaved with the sequence. Only these
    // forms are accepted: a 32-bit load or sign-extending load from
    // [base + disp8], or a RIP-relative lea. Each names at most one register
    // it reads (the base) and one it writes.
    struct Interleaved
    {
        size_t length = 0;
        int written = -1;
        int base = -1;
    };

    std::optional<Interleaved> DecodeInterleaved(const uint8_t* p)
    {
        size_t i = 0;
        uint8_t rex = 0;
        if ((p[0] & 0xF0) == 0x40)
            rex = p[i++];

        const bool rexR = (rex & 0x04) != 0;
        const bool rexB = (rex & 0x01) != 0;
        const bool rexX = (rex & 0x02) != 0;
        const uint8_t opcode = p[i++];
        const uint8_t modrm = p[i++];
        const int mod = modrm >> 6;
        const int reg = ((modrm >> 3) & 7) + (rexR ? 8 : 0);
        const int rm = (modrm & 7) + (rexB ? 8 : 0);

        // mov r32, [base + disp8] and movsxd r64, [base + disp8]
        if ((opcode == 0x8B || (opcode == 0x63 && (rex & 0x08))) && mod == 1 &&
            (modrm & 7) != kRsp && !rexX)
            return Interleaved{i + 1, reg, rm};

        // lea r64, [rip + disp32]
        if (opcode == 0x8D && (rex & 0x08) && (modrm & 0xC7) == 0x05)
            return Interleaved{i + 4, reg, -1};

        return std::nullopt;
    }

    struct Site
    {
        uint8_t* begin = nullptr;
        size_t headLength = 0;
        int source = -1;
        std::optional<Interleaved> first;
        uint8_t* tail = nullptr;
        std::optional<Interleaved> second;
        uint8_t* final = nullptr;
        size_t finalLength = 0;
        int dest = -1;
    };

    // Parses the sequence at the magic. Returns nothing unless every byte is
    // accounted for and the rewrite is provably equivalent.
    std::optional<Site> Parse(uint8_t* p, const uint8_t* end)
    {
        if (end - p < 48 || std::memcmp(p, kMagic.data(), kMagic.size()) != 0)
            return std::nullopt;

        Site site{};
        site.begin = p;

        // imul src (one operand)
        uint8_t* q = p + kMagic.size();
        bool extended = false;
        if (*q == 0x41)
        {
            extended = true;
            ++q;
        }
        if (q[0] != 0xF7 || (q[1] & 0xF8) != 0xE8)
            return std::nullopt;
        site.source = (q[1] & 7) + (extended ? 8 : 0);
        if (site.source == kRax || site.source == kRdx || site.source == kRsp)
            return std::nullopt;
        q += 2;
        site.headLength = static_cast<size_t>(q - p);

        if (std::memcmp(q, kSar.data(), kSar.size()) != 0)
        {
            site.first = DecodeInterleaved(q);
            if (!site.first)
                return std::nullopt;
            q += site.first->length;
        }

        if (std::memcmp(q, kSar.data(), kSar.size()) != 0 ||
            std::memcmp(q + kSar.size(), kRound.data(), kRound.size()) != 0)
            return std::nullopt;
        site.tail = q;
        q += kTailLength;

        if (q[0] != 0x6B && !(q[0] == 0x44 && q[1] == 0x6B))
        {
            site.second = DecodeInterleaved(q);
            if (!site.second)
                return std::nullopt;
            q += site.second->length;
        }

        // imul dest, edx, 50
        site.final = q;
        bool destExtended = false;
        if (q[0] == 0x44)
        {
            destExtended = true;
            ++q;
        }
        if (q[0] != 0x6B || (q[1] & 0xC7) != 0xC2 || q[2] != kTimerScale)
            return std::nullopt;
        site.dest = ((q[1] >> 3) & 7) + (destExtended ? 8 : 0);
        site.finalLength = static_cast<size_t>(q + 3 - site.final);
        if (site.dest == kRsp)
            return std::nullopt;

        // The rewrite holds the product in dest from the head onward, and edx
        // differs from the original until the tail. Neither interleaved
        // instruction may read rax, rdx or dest, and neither may write rdx or
        // dest. The first runs before the tail, where eax differs too, so it
        // may not write rax either: that would be read back by nothing in the
        // original, but the rewrite would then lose a product held in eax.
        const auto touches = [&site](const Interleaved& in, int reg) {
            return in.base == reg || in.written == reg;
        };
        for (const auto* in : {&site.first, &site.second})
        {
            if (!*in)
                continue;
            if ((*in)->base == kRax || touches(**in, kRdx) || touches(**in, site.dest))
                return std::nullopt;
        }
        if (site.first && site.first->written == kRax)
            return std::nullopt;

        // After the tail the original holds eax = 0. The rewrite matches that
        // when dest is edx and holds the product there when dest is eax. For
        // any other dest, rax must be overwritten before the multiply.
        if (site.dest != kRax && site.dest != kRdx &&
            !(site.second && site.second->written == kRax))
            return std::nullopt;

        return site;
    }

    // True if src was loaded from the 300 Hz tick through the getter shortly
    // before the sequence: call getter, then mov src, [rax + disp8].
    bool LoadsTick300(const Site& site, const uint8_t* getter, int8_t displacement)
    {
        const uint8_t* const p = site.begin;
        for (const uint8_t* call = p - kSourceWindow; call + 5 <= p; ++call)
        {
            if (call[0] != 0xE8 || memory::ResolveRipRelative(call + 1, call + 5) != getter)
                continue;

            const uint8_t modrm = static_cast<uint8_t>(0x40 | ((site.source & 7) << 3));
            for (const uint8_t* load = call + 5; load + 3 <= p; ++load)
            {
                const bool needsRex = site.source >= 8;
                const uint8_t* op = load;
                if (needsRex)
                {
                    if (op[0] != 0x44)
                        continue;
                    ++op;
                }
                else if (load > call + 5 && (load[-1] & 0xF0) == 0x40)
                {
                    // A REX byte in front would make this a different register.
                    continue;
                }

                if (op + 3 <= p && op[0] == 0x8B && op[1] == modrm &&
                    static_cast<int8_t>(op[2]) == displacement)
                    return true;
            }
            return false;
        }
        return false;
    }

    // Small encoder for the three instruction forms the rewrite needs. Each
    // returns the bytes written.
    size_t EmitRex(uint8_t* out, int reg, int rm)
    {
        const uint8_t rex = static_cast<uint8_t>(0x40 | (reg >= 8 ? 4 : 0) | (rm >= 8 ? 1 : 0));
        if (rex == 0x40)
            return 0;
        out[0] = rex;
        return 1;
    }

    uint8_t ModRm(int reg, int rm)
    {
        return static_cast<uint8_t>(0xC0 | ((reg & 7) << 3) | (rm & 7));
    }

    size_t EmitImul10(uint8_t* out, int dest, int source)
    {
        size_t n = EmitRex(out, dest, source);
        out[n++] = 0x6B;
        out[n++] = ModRm(dest, source);
        out[n++] = 10;
        return n;
    }

    size_t EmitMovEdx(uint8_t* out, int source)
    {
        size_t n = EmitRex(out, source, kRdx);
        out[n++] = 0x89;
        out[n++] = ModRm(source, kRdx);
        return n;
    }

    size_t EmitTest(uint8_t* out, int reg)
    {
        size_t n = EmitRex(out, reg, reg);
        out[n++] = 0x85;
        out[n++] = ModRm(reg, reg);
        return n;
    }

    // Builds the replacement for the whole span and writes it in one copy.
    bool Rewrite(const Site& site)
    {
        uint8_t* const begin = site.begin;
        uint8_t* const end = site.final + site.finalLength;
        const size_t span = static_cast<size_t>(end - begin);

        std::array<uint8_t, 64> code{};
        if (span > code.size())
            return false;
        std::memcpy(code.data(), begin, span);

        uint8_t* const head = code.data();
        uint8_t* const tail = code.data() + (site.tail - begin);
        uint8_t* const final = code.data() + (site.final - begin);

        std::array<uint8_t, 16> scratch{};
        size_t n = 0;

        // Head. edx is copied first so a dest that is also src still works.
        if (site.dest != kRdx)
            n += EmitMovEdx(scratch.data() + n, site.source);
        n += EmitImul10(scratch.data() + n, site.dest, site.source);
        if (n > site.headLength)
            return false;
        std::memset(head, kNop, site.headLength);
        std::memcpy(head, scratch.data(), n);

        // Tail.
        if (site.dest == kRdx)
        {
            std::memset(tail, kNop, kTailLength);
            tail[0] = 0x31; // xor eax, eax
            tail[1] = 0xC0;
        }
        else
        {
            static constexpr std::array<uint8_t, kTailLength> kDivideByFive = {
                0x69, 0xD2, 0x34, 0x33, 0x00, 0x00, // imul edx, edx, 0x3334
                0xC1, 0xEA, 0x10,                   // shr edx, 16
            };
            std::memcpy(tail, kDivideByFive.data(), kTailLength);
        }

        // Final.
        n = EmitTest(scratch.data(), site.dest);
        if (n > site.finalLength)
            return false;
        std::memset(final, kNop, site.finalLength);
        std::memcpy(final, scratch.data(), n);

        memory::ProtectGuard guard(begin, span);
        if (!guard.ok())
            return false;

        std::memcpy(begin, code.data(), span);
        ::FlushInstructionCache(::GetCurrentProcess(), begin, span);
        return true;
    }

    const char* RegisterName(int reg)
    {
        static constexpr const char* kNames[] = {"eax", "ecx",  "edx",  "ebx",  "esp",  "ebp",
                                                 "esi", "edi",  "r8d",  "r9d",  "r10d", "r11d",
                                                 "r12d", "r13d", "r14d", "r15d"};
        return reg >= 0 && reg < 16 ? kNames[reg] : "?";
    }
} // namespace

bool mgs4::InstallActionTimerFix()
{
    const frame_timing::Layout& timing = frame_timing::Get();
    if (!timing.valid() || !timing.timeBlockGetter)
    {
        logging::Error("timers: the frame timing struct is unavailable");
        return false;
    }

    if (timing.tickDelta300InBlock <= 0 || timing.tickDelta300InBlock > 0x7F)
    {
        logging::Error("timers: the 300 Hz tick is not at a byte displacement in its block");
        return false;
    }
    const auto displacement = static_cast<int8_t>(timing.tickDelta300InBlock);

    const module_info::Section& text = module_info::Text();
    uint8_t* const textEnd = text.begin + text.size;

    size_t patched = 0;
    size_t interleaved = 0;
    size_t failed = 0;

    for (uint8_t* p = text.begin + kSourceWindow; p + 64 < textEnd; ++p)
    {
        if (p[0] != kMagic[0])
            continue;

        const std::optional<Site> site = Parse(p, textEnd);
        if (!site || !LoadsTick300(*site, timing.timeBlockGetter, displacement))
            continue;

        const uintptr_t rva = reinterpret_cast<uintptr_t>(p) - module_info::Base();
        if (!Rewrite(*site))
        {
            ++failed;
            logging::Error("timers: failed to rewrite the conversion at rva {:#x}", rva);
            continue;
        }

        ++patched;
        if (site->first || site->second)
            ++interleaved;
        if (site->dest != kRax)
            logging::Info("timers: conversion at rva {:#x} writes {}", rva, RegisterName(site->dest));

        p = site->final + site->finalLength - 1;
    }

    if (patched == 0)
    {
        logging::Error("timers: no 300 Hz to 60 Hz timer conversions were found");
        return false;
    }

    logging::Info("timers: rewrote {} tick conversions ({} with scheduled instructions){}", patched,
                  interleaved, failed ? std::format(", {} failed", failed) : std::string());
    return failed == 0;
}
