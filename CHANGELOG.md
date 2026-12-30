# Changelog

Versions run `0.1a` through `0.7a` in alpha, `0.7b` onward in beta, and `1.0r`
at release. `0.8` covers physics work; `0.9` covers everything else. Each version covers a chunk of work rather than a single commit.

From 0.9b, work targets game build `[Code]6d450a00` (2026-10-27, Steam build
26451734), `mgs4.exe` md5 `8d3bd83ed2a6a1973774c920588e0d16`. Earlier versions
target `[Code]a84606af` (2026-08-25), md5 `48e656dae7fb7e85ec162d25aa7a311f`.

---

## 0.9c, the motorcycle chase crash

At 240 fps the game could crash during the motorcycle chase with Big Mama.

A breaking object scatters gravel for its first 0.15 seconds, spawning three
effects every frame, and each effect holds one of 1023 index buffers for 6
seconds. At 60 fps that is about 27 per object; at 240 it is about 108. The
intro alone has over 300 in use, so on that footing about seven objects breaking
close together would use up the pool. The engine does not check for that, and
wrote through slot -1.

- The gravel now spawns on native 60 Hz frames only, which also restores the
  stock amount of it. New setting: `GateDebris`.
- New effects of this kind are declined while 64 or fewer index buffers are
  left. The engine already allows for an effect failing to create. The first
  time it happens is logged as a warning.
- The survey log reports effects created and declined, and the peak number of
  index buffers in use.

Played through at 240 since, on into Shadow Moses, without crashing.

---

## 0.9b, the October update, the camera, and timers that stood still

Support for the October 2026 game update, a rebuilt camera correction, and
fixes for several systems that had never been addressed.

### The game update

Two signatures broke and, less visibly, the engine's frame timing struct gained
a field, which moved every value the timing fixes read from it. Hardcoded
offsets into that struct would have kept "working" while reading the wrong
fields. Its address and every field in it are now read out of the instructions
that use them, then checked against the function that writes them; if the two
disagree, no timing fix is installed. The cutscene fields used below are
resolved the same way.

### The camera

The 0.8c correction rescaled the camera update's whole change by one factor.
That was wrong in both directions: the default mode's step is already limited
by frame time, so it was being slowed when it was correct, while the routines
that were actually too fast were never corrected at all. The smoothing leaf 0.8c
credited with driving the crawl spaces turned out to be unreachable; nothing in
the game calls it, and the update has since removed it.

Each routine now gets the correction its own form needs:

- Turning: the velocity integrator's speed is scaled so the angle covered per
  second, and how the turn ramps, match 60 fps exactly. The camera previously
  turned about 3.5 times too fast at 240. The fractional angle is carried
  between frames, so slow turns no longer truncate to nothing.
- Look-around: the per-call smoothing factor is made framerate independent.
- Lean: the per-call limit is scaled by frame time, the form the engine already
  uses for the same step elsewhere.
- Auto-follow: the per-call swing back behind the player is scaled by frame
  time, with the same fraction carry.

The crawl spaces exercise turning, leaning and auto-follow together.

### Scripted timers

Twenty-nine places convert the 300 Hz tick to 60 Hz units by integer division.
Above 60 fps that rounds to zero every frame and the timer never advances. This
is what left enemies standing where they should walk off, and timed sequences
that never ended. Each is rewritten in place to the exact equivalent without the
rounding. The rewrite was checked by executing every original and rewritten
sequence natively over the full range of tick counts and comparing all
registers and flags. New setting: `FixActionTimers`.

### Button-mash prompts

The press window is counted in calls, so at 240 it covered a quarter of the
time and prompts were much harder to clear. Press history now advances only on
native 60 Hz frames. New setting: `GateMashInput`.

### Cutscene control

Gating cutscene playback dropped commands sent to the cutscene on skipped
frames, so pause and resume could be ignored, and recorded only part of a
pause, so the cutscene jumped ahead of its audio on resume. Commands are now
carried to the next update that runs, the pause clock runs every frame, and
timeline restarts are let through on any frame.

### Wind and rigid-body physics

Wind is gated to the native 60 Hz tick, so light geometry no longer takes
proportionally more push at higher framerates (`GateWind`). Rigid-body physics
is held to the world's own fixed step by banking real time and releasing whole
steps, which stops small linked bodies such as pendants from jittering
(`FixPhysicsTiming`). At or near the world's own rate, frames pass through
untouched.

### Coats, hair and chains moving too fast

Two solvers were still advancing a whole 60 Hz step on every frame, which is
four times their speed at 240. Both come down to the same engine behaviour: the
shared task timing never reports less than one 60 Hz tick for a frame.

- The direct cloth solver, which drives some coats and accessories, asks for
  its step from an owner routine that the cloth correction never reached. It
  now simulates on native 60 Hz ticks only. On the frames between, its owner
  still runs with simulation skipped, and the solver's own closing work is
  repeated against the buffer it last wrote: its bones are republished and its
  transform is copied into the slot the renderer draws from. Skipping that
  work is what left a doubled garment when this solver was gated in 0.8b.
  Every offset involved is read from the solver's instructions. New setting:
  `DirectClothTiming`.
- Hair and chain instances other than Snake's bandana took the stock step
  outside cutscenes. They now get the real frame time, which the hair solver
  turns into one substep worth the right fraction of a tick. New setting:
  `HairFollowsFrameTime`.

### Snake's bandana in cutscenes

The bandana was held to the cutscene's 60 Hz rate like other hair. A character
riding a vehicle moves every frame even during a cutscene, so a bandana updated
60 times a second trailed behind the head. It now steps every frame in
cutscenes as it does in gameplay. New setting: `BandanaFollowsCutscene`.

### Flicker on hair, straps and gear in cutscenes

Gating a bone-driven solver to 60 Hz has a cost that is easy to miss. The
character's animation writes its rest pose into the bone palette every frame,
and a solver overwrites the bones it drives only on the frames it runs. On the
frames in between, the rest pose shows, so hair and dangling gear alternate
between two shapes several times per 60 Hz tick. At high framerates that reads
as flicker, or as a faint second copy.

- Strip cloth now keeps each solve's result, with the anchor bone it was solved
  against. On the frames in between, every tip the animation reset is given its
  last simulated pose back, carried along by however far its anchor has moved.
  A tip is only written if it holds exactly the animation's rest pose, so a
  bone owned by anything else is never touched. Solves are captured where they
  complete, including those handed to a worker job. New setting:
  `ClothHoldPose`.
- Hair and chains other than the bandana are no longer gated in cutscenes. They
  run every frame on the real frame time, so there is no frame for the rest
  pose to show through. New setting: `HairFollowsCutscene`.

### Signal Interceptor text

The Signal Interceptor types out station names one character every 8 frames and
scrolls its list every 60, so at 240 both ran four times too fast. Its text
update now runs on native 60 Hz frames only. New setting:
`GateSignalInterceptor`.

### Crash at startup with a high framerate saved

The hook that lets a rate above 60 through the engine's clamp resumed at the
wrong address, so the game crashed within a second of launch whenever it applied
the saved rate after the hook was in place. Usually the game got there first,
which made the crash look random. The hook now resumes at the clamp's own store
instruction, and checks that instruction before installing.

### Smaller changes

- Settings are re-read from the ini once a second while the game runs.
- The log is capped at 10 MB per session. Routine lines stop at 9 MB, which
  leaves room for warnings and errors.
- The section dumper takes `.data`'s size from the section table rather than a
  constant.

---

## 0.8c, the jacket and the camera

Two problems that both came down to a rate being applied where it did not
belong, plus the first correction aimed at something other than cloth.

### Snake's jacket

Snake's coat was the last cloth holdout, and it took several passes because a
fix in gameplay kept reintroducing the fault in cutscenes and the other way
round. The cause was that the jacket is driven by two different clocks depending
on context, and any single correction is right for one of them and wrong for the
other. During a cutscene its anchor points move at the cutscene's gated 60 Hz;
during gameplay they move at the frame rate.

The resolution was to stop correcting the jacket at all and let its solver step
itself. It already receives a correct per-frame delta from its caller, which was
confirmed by logging its step against the frame delta and finding them
identical, so every adjustment applied on top of that was making a correct value
wrong. The jacket is now excluded from the shared task timing substitution, and
that exclusion is tested before the cloth scope check so it wins when both apply.

Verified in gameplay and in cutscenes at 240, along with the NPC coats and
Meryl's earring, which had been collateral damage from earlier attempts at this.

### Camera turn smoothing

The camera turns roughly four times too fast at 240. It is most obvious crawling
through a duct, where the camera is meant to move slowly and reads instead as
the stick being far too sensitive.

The camera settles towards where the stick is pointing by exponential smoothing:

    target  = input * 5.859375
    current = current + (target - current) * (1/3)

There is no frame time anywhere in that. The fraction is per call, not per unit
of time, so the camera converges once per frame regardless of how long the frame
was. At 60 fps that is the intended feel; at 240 the same step runs four times
as often and the camera arrives four times sooner.

The framerate independent form of that smoothing is

    factor = 1 - (1 - 1/3) ^ (delta * 60)

which is 1/3 at 60 fps and about 0.096 at 240, so the camera covers the same
ground per unit of time at any rate.

The 1/3 constant is shared with 78 other references in the constant pool, so it
cannot be patched in place. The correction works on the result instead: the step
is linear in its factor, so rescaling the change the original step made by the
ratio of the corrected factor to the stock one lands on exactly the value a
correctly stepped smoothing would have produced. That needs no knowledge of the
target or of either constant, and when the update takes its early out and
changes nothing the rescaled change is zero, so the correction is inert rather
than wrong.

Two functions run this step and both are hooked. The second is a small leaf
function that carries no unwind data, so it does not appear in the exception
directory and was not found by walking function boundaries. It was located by
following references to the turn multiplier into a gap in that directory. It is
the one that drives the confined crawl spaces, which is why the first attempt,
aimed only at the general camera update, counted zero calls in a duct.

Controlled by `FixCameraTurnRate`, on by default.

### Also

- The shared task timing substitution is on again by default, scoped to cloth
  solvers only. Turning it off wholesale in 0.8b was as wrong as applying it
  everywhere had been: cloth in delta mode depends on it. The new
  `TaskTimingScope` setting selects between cloth solvers and every task, for
  diagnosing anything outside cloth that animates too fast.

- The survey now reports camera and crawl camera call rates alongside the
  existing per system counters.

### Known open

- The Signal Interceptor display cycles about four times too fast at 240.
  `Searching...` and the station names are localization strings, so this is the
  item's own display timer rather than a physics step. It does not pass through
  the shared simulation task timing: widening the substitution from cloth only
  to every task left the substitution count unchanged, which means every task
  reaching that function is already a cloth task. Deferred to 0.9.

- Naomi's necklace still sways further than it should. Cosmetic, and much
  improved from where it started.

---

## 0.8b, cutscene physics

Physics work. Nearly every remaining problem turned out to be one of two
things: something running at a different rate to whatever moves it, or a
correction being applied more widely than it should have been.

- Cloth now runs at the cutscene's rate while a cutscene is playing, and at the
  frame rate otherwise. Cutscene playback is gated to 60 Hz, so the animation
  moving a garment's anchor points advances at 60 Hz while cloth simulated at
  the frame rate takes several steps against anchors that have not moved and
  then lurches when they jump. That single cause accounted for most of the
  reported problems: Sunny's clothes and apron, Naomi's coat, necklace and
  hoodie laces, and the NPC coats at the start of Act 3.

- The shared simulation task timing correction is now off by default. It applied
  one adjustment to every simulation task in the game, and testing found it was
  the cause of Snake's coat, the NPC coats and Meryl's earring behaving badly
  above 60 fps. Those solvers already receive a correct per-frame delta from
  their callers, confirmed by logging the jacket's step against the frame delta
  and finding them identical.

  It was originally credited with fixing the headdress and scarf, but it shipped
  alongside the cloth producer changes and was never isolated from them, so that
  credit is unproven. Kept behind a setting rather than removed: if something
  does need it, the correct form is a selective version that adjusts only the
  tasks that want it.

- The hair fixed step now applies to one hair instance rather than all of them,
  matched by chain count. Applying it to every instance fixed Snake's bandana
  and broke other characters' hair and jewellery, which is the same mistake in
  miniature: a correction one system needed being applied to systems that did
  not.

- Every simulation system now reports its rate over a short interval, alongside
  the measured frame rate. A system running at a rate that does not match
  whatever drives it is the one out of step, and that is not visible from
  cumulative counters. This is what identified the cutscene mismatch, and what
  showed the jacket solver had never once run in any scene tested before Act 3.

- New settings: `ClothFollowsCutscene`, `SubstituteTaskTiming`,
  `ExcludeJacketFromTaskTiming`, `HairFixedStepChainCount`,
  `SurveyIntervalSeconds`.

The recurring lesson, stated once because it came up in four separate places: a
simulation must advance at the rate of whatever moves its inputs, and a
correction should be applied to the systems that need it rather than to
everything.

---

## 0.7d, log clarity

- The frame delta sanity check no longer warns on every launch. It ran at
  install time, before the game had rendered a frame, so the value was
  legitimately zero and the warning was misleading rather than informative. It
  now checks on first use, where the value actually matters, and reports the
  measured delta and framerate instead:

      cloth: frame delta is 0.00417s (240 fps)

  It warns only if the value is genuinely implausible, and only once.

---

## 0.7c, hair solver

- Fixed Snake's bandana floating above his head instead of draping, at any
  framerate above 60. Visible for most of the game.

  The bandana runs through a hair solver, separate from the cloth solver, and it
  was receiving the real frame delta along with every other simulation task.
  That solver integrates gravity per step while its chain constraints keep their
  stiffness regardless, so a shorter step scales gravity down and the chain never
  settles. It now gets a fixed step near 1/60 whatever the framerate, and a
  single step so the engine does not compensate by running several. Switchable
  via `HairFixedStep`.

  Measured afterwards at 240: the engine already calls the hair solver at around
  76 times a second rather than once per frame, so the fixed step gives the right
  speed without also needing to be rate-limited.

- Removed the remains of an abandoned approach to cloth timing, and a duplicate
  hook on the hair solver left over from when it was only being observed.

Note on the crash dumps produced during development: most were caused by
replacing the DLL while the game was still running, not by the mod. One was a
genuine bug and is fixed, in 0.7b. No crash has been seen in normal gameplay.

This completes the timing work. Three systems needed three different treatments,
which is worth recording because a single approach applied to all of them does
not work:

| System | Treatment | Reason |
|---|---|---|
| Cutscenes | Gate to native 60 Hz | Owns its own timeline end to end |
| Cloth | Simulate every frame on the real delta | One stage of a per-frame pipeline |
| Hair | Fixed step near 1/60, every call | Stiff solver, unstable on a short step |

---

## 0.7b, cloth and simulation timing

First beta. Everything the mod sets out to correct is now correct at both 120
and 240, confirmed in game.

- Corrected the engine's shared simulation task timing. All simulation work is
  scheduled through one function that converts frame time into a step size and a
  substep count; it now receives the real frame delta rather than a step sized
  for 60 Hz. This alone fixed the headdress and scarf.
- Cloth is now simulated every frame using that same real frame delta.
- Added `ClothMode`, which selects between simulating every frame (`delta`, the
  default) and running the solver only on native 60 Hz frames (`gate`).
- Fixed a crash caused by a mid-function redirect that left a callee-saved
  register holding a stale value. The fault surfaced over a megabyte away from
  the hook, in unrelated code, because the bad value propagated outward until
  something used it as a pointer.
- Added observation-only hooks that report which cloth solver handles which
  garment, so a specific garment can be matched to the code that drives it.
- Fixed the periodic counters returning early when one counter was zero, which
  had been suppressing every other line during normal gameplay.

The reasoning worth keeping: gating a system to its native rate is correct when
that system owns its own timeline end to end, which is why it works for
cutscenes. It is wrong for a system that is one stage of a per-frame pipeline.
A garment whose solver runs on only half the frames ends up inconsistent with
everything around it that runs on all of them, which showed on screen as a
doubled, semi-transparent copy of the garment. Several attempts to fix that by
changing what a skipped frame did all failed for the same reason: the premise,
not the detail, was wrong.

---

## 0.7a, framerate selection and 240 fps

- Added a fourth entry to the in-game picker, giving 30 / 60 / 120 / 240. The
  stock count of three came from a six-byte helper returning 3 and an unrolled
  filler; the menu's own list is already sized for 30 entries, so this is a
  count patch plus a hook that supplies the values.
- `PickerValues` now accepts up to eight rates.
- Fixed character movement and animation running slow above 60 fps. Character
  control advances in whole ticks of a 300 Hz counter, and 300 divides evenly by
  60 but not by 120 or 240, so the fractional part of every frame was discarded.
  The remainder is now carried between frames. The error was subtle at 120 and
  around four fifths speed at 240.
- Fixed the chosen framerate not surviving a relaunch. The engine resolves its
  target once from a config lookup that finds nothing here, falls back to a
  hardcoded 60 and memoizes that, never consulting the value the game itself
  saved on quit. The saved choice is now read and seeded before the engine first
  asks.
- Bypassed a clamp in the config-apply path that snapped any requested rate
  above 60 back down to 60, which had been undoing the seed.
- The target framerate is also reasserted on a timer, because at least one other
  code path writes it directly and bypasses that clamp entirely.
- Fixed a live menu change being fought back to the startup value. The desired
  rate is now re-read each second, so selecting a different rate applies within
  about a second instead of requiring a relaunch.
- Corrected the earlier reading of a nearby constant as a maximum framerate cap.
  It is a platform identifier. No cap stands in the way of 240; the real ceiling
  is the 300 Hz character tick, which puts the hard limit at 300 fps.

---

## 0.6a, cutscene timing

The one subsystem that does not scale above 60 fps.

- Integrated `safetyhook` for inline hooking, cross compiled under mingw-w64
  alongside Zydis.
- Located the engine's frame timing structure by two independent derivations
  that agree: a `lea` inside the cutscene update resolves to its base, and a
  `movss` inside the camera update resolves 0x18 into the same structure.
- Hooked the cutscene ("polygon demo") update and gated it on the engine's
  60 Hz tick counter, so cutscenes advance at their native rate while the game
  continues rendering at the selected framerate. The framerate is not capped.
- Added periodic call counters for the hook, so the log alone shows whether it
  is firing on the frames expected. At 120 fps roughly half of calls should be
  gated out; at 60 fps, none.
- New `GateCutscenes` setting.

Established during testing at 120 fps: gameplay, animation and audio are all
correct without intervention, because the engine drives them from a real frame
delta. Cutscene playback was the only clearly broken system.

---

## 0.5a, code analysis pipeline

`mgs4.exe` is wrapped by Steam's DRM stub, so `.text` is ciphertext on disk and
signatures cannot be developed against the shipped file. This version builds the
tooling to work around that.

- Replaced the DRM unpack detector. The first attempt sampled `.text` for `int3`
  padding at fixed strides and never fired, because that probe almost never
  lands on inter-function padding; it read 0.0000 even on fully decrypted code.
- New detector anchors on `.pdata`, which is not encrypted and holds 90,583
  verified function entry points. It samples known function starts and tests
  whether the byte there can legitimately begin a function. Measured in game:
  0.101 while encrypted, 0.977 once decrypted, with the transition about 200 ms
  after the worker thread starts.
- Added a section dumper that writes decrypted `.text`, `.rdata` and `.data` to
  disk, off by default.
- `tools/rebuild_dump.py` splices a dump into a copy of the shipped executable
  at the matching file offsets. Every field other than the section bytes is
  already correct in the original, so the result is a valid PE that disassembles
  at the right addresses with no header surgery.
- `tools/mksig.py` derives a minimal unique signature for a function, wildcarding
  the operands that move on a relink (RIP-relative displacements, rel32 branch
  targets) and reporting the shortest prefix that still matches exactly once.
- New `DumpSections` setting.

---

## 0.4a, framerate picker

The headline feature.

- Located the picker's option array, a terminated list of 32-bit integers, in
  the executable's `.data` section. Found by byte signature rather than a fixed
  address.
- Established that the menu holds no label strings for these values. The
  localization data supplies labels for every enumerated setting and none for
  the numeric ones, so labels are formatted from the integers themselves.
  Rewriting the array is the whole feature.
- The picker now offers 30 / 60 / 120. Verified in game, including that the
  choice persists through the game's own settings file.
- The array is validated for shape before anything is written (plausible rates,
  strictly ascending, correct terminator) and the write is read back to confirm.
  A game update that moves the array will fail loudly rather than corrupt
  whatever now occupies the address.
- The whole array is rewritten rather than a single entry replaced, so the menu
  reads in ascending order.
- Logged the surrounding structure on every run. This is what surfaced the
  engine's maximum framerate cap of 128, which is the obstacle for 240 fps.
- New `PickerValues` and `PatchPicker` settings.

---

## 0.3a, configuration file tooling

The game's `config/*.ecf` files are obfuscated INI, and several settings worth
reaching are only present there.

- Recovered the obfuscation key from the executable's `.rdata`, where it is
  stored in cleartext.
- Determined the transform: a repeating XOR whose key index advances by one byte
  per key length block. A flat repeating XOR decrypts only the first block and
  then desynchronises, which is why the format can look like a stream cipher on
  a first pass.
- `tools/ecf.py` implements decrypt, encrypt, verify and a `set` subcommand for
  editing a single key in place. The transform is an involution, so encrypting
  and decrypting are the same operation.
- All five shipped config files decrypt to fully printable text and re-encrypt
  byte identically, checked by the `verify` subcommand.

---

## 0.2a, core runtime framework

Everything the game specific work is built on.

- File logger. Flushes every line, since a buffered log is useless when the
  process crashes. Logs addresses relative to the module base so entries can be
  pasted straight into a disassembler.
- INI reader with typed getters, defaults, and generation of a commented default
  file when none exists. Parse failures warn and keep the default rather than
  throwing inside the game's process.
- Module and section resolution, including rebasing of statically noted
  addresses onto the runtime image base. The loader does apply ASLR to this
  executable.
- Pattern scanner supporting wildcards, anchored on the first non-wildcard byte
  for a fast reject. Callers can count matches, so a signature that has become
  ambiguous is detected instead of silently resolving to the first hit.
- RAII guard for page protection changes, restoring the original protection on
  scope exit, plus typed read and write helpers.
- RIP-relative operand resolver taking an explicit instruction end, so it is
  correct for instructions with a trailing immediate.

---

## 0.1a, build system and injection

- Cross compile to a Windows x64 DLL with mingw-w64, driven by CMake and Ninja.
- `build.sh` with `clean` and `install` subcommands. It re-enters the build
  container automatically when the cross compiler is not on `PATH`, so it works
  from either inside or outside.
- Container recipe for immutable distributions, where a toolchain cannot be
  installed into the root filesystem.
- Proxy DLL impersonating a system DLL that the game imports directly, so the
  game's own import table loads the mod before the executable's entry point runs
  and no external loader is required.
- Export forwarding is bound lazily, on first call, to the real system DLL
  loaded by absolute path. Resolving under the loader lock would risk a deadlock,
  and the forwarded functions cannot be called before the worker thread runs.
- The impersonated DLL is a build option rather than hardcoded.
- Exports are restricted to exactly the forwarded set, so none of the mod's own
  symbols leak into the export table.
- Bootstrap moved off `DllMain` onto a worker thread.
