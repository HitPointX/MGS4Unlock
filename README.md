# MGS4Unlock

A framerate unlocker for *METAL GEAR SOLID 4: Guns of the Patriots, Master Collection Version*.

The game ships with a "Max Frame Rate" setting offering 30, 40 and 60. This mod
replaces that list with 30, 60, 120 and 240, makes the choice stick, and
corrects the engine systems that do not scale correctly above 60.

Current version: **0.9c** (beta)

## Status

| Area | State |
|---|---|
| Injection via proxy DLL | Working |
| Picker showing 30 / 60 / 120 / 240 | Working, verified in game |
| Selection persists across relaunches | Working, verified in game |
| Changing the selection without a relaunch | Working, verified in game |
| 120 and 240 fps rendering | Working, verified in game |
| Gameplay, animation and audio | Correct at 120 and 240 |
| Character movement and animation speed | Corrected, verified at 240 |
| Cutscene playback | Corrected, verified in game |
| Cloth in gameplay | Corrected, verified at 120 and 240 |
| Cloth in cutscenes | Corrected, verified at 240 |
| Coats and jackets, Snake and NPCs | Corrected, verified at 240 |
| Hair, chains and small accessories | Corrected, verified at 240 |
| Snake's bandana | Corrected, verified at 120 and 240 |
| Snake's jacket, gameplay and cutscenes | Corrected, verified at 240 |
| Meryl's earring | Corrected, verified at 240 |
| Camera turning, look-around, lean and auto-follow | Corrected, pending confirmation in game |
| Scripted timers (enemies left standing, sequences that never end) | Corrected, pending confirmation in game |
| Button-mash prompts | Corrected, pending confirmation in game |
| Pausing and resuming cutscenes | Corrected, pending confirmation in game |
| Wind on light geometry | Corrected, pending confirmation in game |
| Pendants and chains (rigid-body physics) | Corrected, pending confirmation in game |
| Coats and accessories on the direct cloth solver | Corrected, pending confirmation in game |
| Hair and chains other than the bandana, outside cutscenes | Corrected, pending confirmation in game |
| Snake's bandana in cutscenes on a moving vehicle | Corrected, verified at 240 |
| Hair, straps and gear flickering in cutscenes | Corrected, pending confirmation in game |
| Signal Interceptor station text | Corrected, verified at 240 |
| Debris from breaking scenery | Corrected, verified at 240 |
| Stability | Motorcycle chase crash fixed in 0.9c, verified at 240, testing ongoing |

This is beta software. It writes to another process's memory and installs code
hooks. Do not use it in any online mode.

## Requirements

- METAL GEAR SOLID 4: Guns of the Patriots, Master Collection Version (Steam app 2492670)
- A display capable of the framerate you select. Selecting 120 on a 60 Hz panel
  will not produce 120 fps.

Targets game build `[Code]6d450a00` (2026-10-27, Steam build 26451734), the
current one at the time of writing. Earlier builds are no longer supported.
Signatures are version sensitive; see [Game updates](#game-updates).

## Installation

Copy `dbghelp.dll` into the directory containing `mgs4.exe`:

```
.../steamapps/common/METAL GEAR SOLID 4/MGS4/dbghelp.dll
```

`MGS4Unlock.ini` is created next to it on first launch, and the log is written
to `logs/MGS4Unlock.log`.

### Linux and Steam Deck

Wine will not load a native DLL over one of its builtins unless told to. Add
this to the game's Steam launch options:

```
WINEDLLOVERRIDES="dbghelp=n,b" %command%
```

Without it the mod loads nothing and the log file will not appear.

### Verifying it loaded

`logs/MGS4Unlock.log` should open with something like:

```
[I] MGS4Unlock v0.9c loaded, impersonating dbghelp.dll
[I] proxy: forwarding to C:\windows\system32\dbghelp.dll (9 exports resolved, 0 missing)
[I] picker: extended the menu from 3 to 4 options
[I] timing: cutscene playback gated to its native 60 Hz tick
```

## Configuration

`MGS4Unlock.ini`, written next to the DLL:

```ini
; MGS4Unlock configuration.

[Settings]
; The rates the in-game picker should offer, replacing the stock 30, 40, 60.
; The menu formats its labels from these numbers, so this is literally what you
; will see. Three or more are supported (up to 8); they are sorted for you.
;
; Note that 240 relies on the engine's 300 Hz character tick, which allows 1.25
; ticks per frame. Above 300 fps that drops below one tick per frame and the
; timing model breaks down, so do not go higher.
PickerValues = 30, 60, 120, 240

; Framerate handed to the engine at startup. 0 follows the choice you made in
; the in-game menu. Set a number here to force it regardless of the menu.
TargetFramerate = 0

; Set to false to leave the picker untouched.
PatchPicker = true

; Gates cutscene playback to the engine's native 60 Hz tick. Without this,
; cutscenes run at double speed above 60 fps.
GateCutscenes = true

; Normalises the player camera above 60 fps: stick turning, the look-around
; offset, leaning, and the camera swinging back behind you. Without this they
; all run faster the higher the framerate. Most obvious crawling through a duct,
; where the camera reads as far too sensitive.
FixCameraTurnRate = true

; Corrects timers that count in 60 Hz units. Above 60 fps they round to zero on
; every frame and never advance, so scripted moments that wait on one stall:
; an enemy that should walk off stands still, a timed sequence never ends.
FixActionTimers = true

; Keeps button-mash prompts at their stock difficulty. Without this, the presses
; needed are counted over a quarter of the time at 240 fps, which makes them
; much harder to clear.
GateMashInput = true

; Corrects character movement and animation speed above 60 fps. Without this,
; animation runs slow, slightly at 120 and noticeably at 240.
FixCharacterTiming = true

; Corrects cloth timing above 60 fps. Without this, cloth sways at double speed
; at 120 and four times at 240.
GateCloth = true

; How cloth is kept at the right rate.
;   delta - simulate every frame using the real frame time (default, correct)
;   gate  - run the solver only on native 60 Hz frames
; Gating produces a doubled, ghosted copy of the cloth here and is kept only for
; comparison.
ClothMode = delta

; While a cutscene is playing, run cloth at the cutscene's rate instead of the
; frame rate. Without this, garments flap and ripple in cutscenes because the
; animation moving them advances at 60 Hz while the cloth simulates faster.
ClothFollowsCutscene = true

; How the direct cloth solver is timed. It drives some coats and accessories,
; and stock it moves four times too fast at 240.
;   gate  - simulate on native 60 Hz ticks, republish in between (default)
;   delta - simulate every frame with the real frame time
;   stock - leave it as shipped
DirectClothTiming = gate

; Give hair and chains other than Snake's bandana the real frame time. Without
; this they move four times too fast at 240 outside cutscenes.
HairFollowsFrameTime = true

; Hold Snake's bandana to the cutscene's 60 Hz rate during cutscenes. Off by
; default, because a bandana updated at 60 Hz trails behind a head that moves
; every frame, as it does riding a vehicle, and reads as floating.
BandanaFollowsCutscene = false

; Hold other hair and chains to the cutscene's 60 Hz rate during cutscenes. Off
; by default: on the frames hair is not simulated it snaps back to its animated
; pose and flickers.
HairFollowsCutscene = false

; While strip cloth (hair strands, straps, dangling gear) runs at 60 Hz, give it
; its last simulated pose on the frames in between instead of letting it snap
; back to its animated pose. Without this it flickers.
ClothHoldPose = true

; Run hair (Snake's bandana, Otacon's bangs) at 60 Hz, holding its last pose,
; carried along with the head, on the frames in between.
HairHoldPose = true

; Give the second resident cloth solver (Naomi's hair, among others) the real
; frame time instead of a whole 60 Hz tick every frame.
OtherClothFollowsFrameTime = true

; Run it at 60 Hz instead, redrawing its last step in between. Without this,
; Vamp's dog tags never come to rest above 60 fps.
OtherClothOnTicks = true

; Substitute the real frame delta into the engine's shared simulation task
; timing, for the tasks that need it. Applies within cloth scope only: other
; solvers already receive a correct per-frame delta and are harmed by it.
SubstituteTaskTiming = true

; Which tasks the timing substitution applies to.
;   cloth - cloth solvers only (default, known good)
;   all   - every task except the jacket and hair, which have their own handling
; Try "all" if something outside cloth animates too fast at high framerates.
TaskTimingScope = cloth

; Leave the jacket solver's stepping to the engine instead of letting the
; shared task timing correction alter it.
ExcludeJacketFromTaskTiming = true


; Give the hair solver a fixed step near 1/60 rather than the real frame time.
; Without this, Snake's bandana floats above his head at high framerates
; instead of draping.
HairFixedStep = true

; Whether the hair solver is held to a single substep per call. Set to false if
; hair looks under-simulated in cutscenes, where the call rate drops to 60 Hz
; and the clamp is no longer masked by the solver running every frame.
HairClampSubsteps = true

; Dumps a window of the hair instance to logs/hair-instance.txt each survey, for
; comparing the same scene at two framerates. Diagnostic only.
DumpHairInstance = false

; Gates the global wind update to the engine's native 60 Hz tick. Without this,
; wind pushes proportionally harder the higher the framerate, and light geometry
; such as hair, pendants and loose cloth lifts and stays lifted.
GateWind = true

; Holds the Signal Interceptor's station text to the native 60 Hz tick. Its typing
; and scrolling are counted in frames, so without this they run four times too
; fast at 240.
GateSignalInterceptor = true

; Holds the gravel thrown out by breaking scenery to the native 60 Hz tick. It is
; spawned every frame, so without this there is four times too much of it at 240,
; which could crash the game in the motorcycle chase.
GateDebris = true

; Holds rigid-body physics to the step the world was tuned for, banking real
; time and releasing it whole. Without this the constraint solver is stepped at
; the frame rate, and small linked bodies such as pendants and chains jitter.
FixPhysicsTiming = true

; Diagnostic. Skips one solver's update entirely, so whatever stops moving on
; screen is driven by that solver. Use it to attribute a garment or accessory to
; the solver that owns it. Leave at none for play.
;   none | clothmanager | clothproducer | hair | jacket | physics | wind
FreezeSolver = none

; Which hair instance gets the fixed step, identified by its chain count. Only
; one instance needs it; the log reports every chain count it sees.
HairFixedStepChainCount = 17

; On frames where the cloth solver is gated, re-publish the last simulated
; transform. Try flipping this to false if cloth shows a doubled or ghosted
; overlay.
ClothPublishOnSkip = true

; Observation-only hooks on the remaining cloth solvers. Reports which garment
; instances each one handles, to identify which solver drives what.
ClothDiagnostics = true

; How often to write the survey line, in seconds. The survey reports each
; simulation system's rate, which is how a misbehaving scene is diagnosed.
SurveyIntervalSeconds = 5

; Writes the decrypted .text/.rdata/.data to dump/ after the DRM stub runs.
; Only needed when developing new signatures; costs ~30 MB per launch.
DumpSections = false

; Milliseconds to wait for the Steam DRM stub to decrypt .text before giving up.
UnpackTimeoutMs = 30000
```

Every feature has its own toggle. When something misbehaves, turning off one
feature at a time is the fastest way to find out which is responsible.

## How it works

### Getting into the process

`mgs4.exe` imports nine functions from `dbghelp.dll`, all of them used only by
its crash handler. The mod ships as a DLL of that name, exporting exactly those
nine as tail jumps through pointers that are bound, on first call, to the real
system DLL loaded by absolute path. The game's own import table therefore loads
the mod before the executable's entry point runs, and no external loader is
needed.

`dbghelp` is chosen over the alternatives because nothing else in the process
depends on it. `winmm` is a smaller export surface but sits in front of the
audio path, so a proxy that got it wrong would break sound.

The impersonated DLL is a build option (`-DPROXY_TARGET=dbghelp|winmm`) rather
than being hardcoded.

### The framerate picker

The selectable rates live in a terminated array of 32-bit integers in the
executable's `.data` section. The section is not encrypted, so the array can be
read and rewritten directly.

The menu holds no label strings for these values. The localization data provides
labels for every enumerated setting (Screen Mode, V-Sync, Graphics Quality,
DirectX Version) and none for the numeric ones, which means the labels are
formatted from the integers themselves. Rewriting the array is therefore the
entire feature: the menu renders the new numbers, and the choice persists
through the game's own settings file as a plain integer.

The array is located by byte signature rather than by a fixed address, its
contents are validated for shape before anything is written, and the write is
read back to confirm it took.

### Timing above 60 fps

Most of the game scales on its own. Gameplay, audio and general animation are
driven from a real frame delta and behave correctly at 120 and 240 with no
intervention. What does not scale falls into two categories, and the difference
between them is worth stating because it explains every fix here.

**Systems running at a rate that does not match whatever moves them.**

*Character control* advances in whole ticks of a 300 Hz counter. 300 divides
evenly by 60, so the framerate the game shipped with loses nothing, but 120
gives 2.5 ticks per frame and 240 gives 1.25, and the fractional part was
discarded every frame. Animation ran slow, subtly at 120 and at roughly four
fifths speed at 240. The remainder is now carried between frames, so the counts
stay whole while their long-run average matches elapsed time.

*Cutscene playback* advances a whole 60 Hz tick per call, so above 60 it plays at
double speed and stalls to resynchronise against the audio. It is gated to run
only on native 60 Hz ticks. The framerate is not capped; only that system is
rate limited.

*Cloth in cutscenes* was the largest single cause of visible problems. Cutscene
playback is gated to 60 Hz, so the animation moving a garment's anchor points
advances 60 times a second, while cloth simulated at the frame rate takes four
steps at 240 fps against anchors that have not moved and then lurches when they
jump. Cloth now runs at the cutscene's rate while a cutscene is playing, and at
the frame rate otherwise. That one change accounted for most of the reported
flapping and rippling.

*Snake's bandana* runs through a hair solver that is stiff and integrates gravity
per step. Given a shorter step, gravity scales down while the chain constraints
keep their stiffness, so the chain never settles and the bandana floats above his
head. It gets a fixed step near 1/60 instead.

**Corrections applied more widely than they should be.**

The engine schedules simulation work through one shared timing function. An
early version of this mod fed it the real frame delta, which sounds right and is
wrong: most solvers already receive a correct per-frame delta from their own
callers, and adjusting it changed how they integrate without fixing anything.
That single global correction turned out to be the cause of Snake's coat, the
NPC coats and Meryl's earring all misbehaving above 60 fps. Turning it off
wholesale was equally wrong, because cloth stepped by real frame time depends on
it. It is now scoped to cloth solvers, with the jacket excluded explicitly, and
that exclusion is tested first so it wins where both would apply.

*Snake's jacket* is the clearest case of a correction belonging nowhere. It is
driven by two clocks depending on context: the cutscene's gated 60 Hz while a
cutscene plays, and the frame rate during gameplay. Every attempt to correct it
for one reintroduced the fault in the other. Its solver already receives a
correct per-frame delta, confirmed by logging its step against the frame delta
and finding them identical, so the fix was to stop correcting it and let the
engine step it.

The same mistake in miniature: the bandana's fixed step was initially applied to
every hair instance, which fixed the bandana and broke other characters' hair and
jewellery. It now applies to one instance, matched by chain count.

**Fixed fractions that are not fixed rates.**

*The camera* is stepped once per frame by four small routines, and each goes
wrong above 60 fps in its own way, which is why an earlier version that rescaled
the camera update's whole effect by one factor was wrong in several places at
once.

Turning integrates a velocity per axis: the velocity decays by a framerate
independent factor and takes stick input scaled by frame time, which looks
right, but it is then added to the view angle once per frame. Its per-frame
value shrinks far less than the frame does, so at 240 the camera turned about
3.5 times as fast. Scaling the turn speed by `(1 - 0.7071 ^ f) / (1 - 0.7071)`,
where `f` is the frame's share of a 60 Hz frame, makes both the angle covered
per second and the way the turn ramps up and down match 60 fps exactly. The
angle is an integer and the fraction was discarded every frame. At 240 a gentle
turn moves a quarter as far per frame as at 60, little enough to truncate to
nothing, so a light stick deflection produced no turn at all. The fraction is
now carried between frames.

The look-around offset settles toward the stick by a third per call, with no
frame time involved, so it converged four times sooner at 240. Its framerate
independent factor is `1 - (2/3) ^ f`. The constant is shared with dozens of
unrelated references, so the correction is applied to the operand at the
instruction that uses it.

Leaning against a wall or the side of a duct moves the offset by at most 40
units per call. The engine's general case limits the same step to
`40 * 60 * delta`, so it already shows the right form; the lean routine just
lacks it, and now gets it. When the camera swings itself back behind the
player, it does so by a fixed amount per call with no frame time either, and
that step is scaled by `f` with the same fraction carry as turning.

The crawl spaces combine three of these at once: slow turns, leaning into the
walls, and the camera swinging back. That is why they showed the problem most.

**Counters that round away at high framerates.**

*Scripted timers* in several actors count elapsed time in 60 Hz units by taking
the 300 Hz tick count, dividing by five in integer arithmetic, and multiplying
by 50. At 60 fps a frame is five ticks and this is exact. Above 60 a frame is
fewer than five, the division gives zero on every frame, and the timer never
advances. An enemy scripted to walk off after a delay stands still, and a timed
sequence never ends. Each of the 29 places doing this is rewritten in place to
the exact equivalent that does not round, ten units per tick. Every register the
original code leaves behind keeps its original value, apart from the one result
that was wrong.

*Button-mash prompts* record whether the button is held on each call and count
presses within a fixed number of calls. The window is measured in calls rather
than time, so at 240 it covers a quarter of the time and the same pressing
rate falls short. The press history now advances only on native 60 Hz frames,
which is exactly what it does at 60 fps.

**Work that gating skipped by mistake.**

Cutscene playback is gated to 60 Hz by skipping its update on the frames in
between. That update also receives control messages, such as pause and resume,
from buffers that turn over every rendered frame, so a message sent on a
skipped frame was lost. A cutscene could ignore a pause, or refuse to resume.
The update also keeps a pause clock that accumulates real per-frame time, so
skipping three frames in four at 240 recorded a quarter of the pause, and the
cutscene jumped ahead of its audio on resume. Messages on skipped frames are
now collected and handed to the next update that runs, the pause clock runs on
every frame, and a timeline restart is let through on any frame.

**The rule all of this points at.** A simulation must advance at the rate of
whatever moves its inputs, and a correction belongs on the systems that need it
rather than on everything. Gating suits a system that owns its own timeline end
to end, such as cutscene playback, and breaks a system that is one stage of a
per-frame pipeline, such as cloth in gameplay.

### Diagnosing a scene

Every simulation system reports its rate over a short interval, next to the
measured frame rate:

```
survey: character 240/s, tick delta 1, remainder 0.250
survey: cutscene ran 60/s (gated 180/s)
survey: direct jacket 240/s (gated 0/s), instance sizes: 87
survey: frame 240/s | cloth 120/s (gated 360/s) | hair 60/s (gated 180/s)
survey: hair chain counts present: 7, 17 (fixed step applied to 17)
```

Whichever system is not running at the rate of whatever drives it is the one out
of step. This is how the cutscene mismatch was found, and it is the fastest way
to identify a garment that is misbehaving in a scene: the instance sizes and
chain counts name which solver owns what, so a specific garment can be matched
to the code that drives it rather than guessed at.

Set `SurveyIntervalSeconds` to control how often it is written.

### Working with an encrypted executable

`mgs4.exe` is wrapped by Steam's DRM stub. Its `.text` section is ciphertext on
disk and is only decrypted in memory after the process starts, which means code
signatures cannot be developed against the shipped file and the mod cannot scan
for anything until decryption has happened.

`.rdata`, `.data` and `.pdata` are not encrypted, and the exception directory in
`.pdata` gives the exact entry point of every function in the image. The mod
uses this to detect decryption: it samples known function starts and asks
whether they currently hold bytes that can legitimately begin a function.
Ciphertext scores around 0.10 by chance, real code scores above 0.97, and the
transition is unambiguous. In practice it completes about 200 ms after the mod's
worker thread starts.

## Building

The build produces a Windows x64 DLL. On Linux this is a cross compile.

### Linux

SteamOS and other immutable distributions cannot install a toolchain into the
root filesystem, so the build runs in a container:

```bash
distrobox create --name mgs4dev --image archlinux:latest
distrobox enter mgs4dev -- sudo pacman -S --noconfirm mingw-w64-gcc cmake ninja git
```

Then, from the project root:

```bash
./build.sh                # configure and build
./build.sh clean          # wipe the build directory first
./build.sh install        # build, then copy into the game directory
```

`build.sh` re-enters the container automatically if the cross compiler is not
already on `PATH`, so it can be run from either side.

Override the impersonated DLL with `PROXY_TARGET=winmm ./build.sh`.

### Windows

Requires a C++20 compiler and CMake. The `cmake/mingw-w64.cmake` toolchain file
is for cross compilation only and should be omitted.

### Dependencies

`safetyhook` is a submodule and pulls in Zydis at configure time. Clone with:

```bash
git clone --recursive <url>
```

## Repository layout

```
src/
  dllmain.cpp        Entry point, bootstraps onto a worker thread
  proxy/             Export forwarding for the impersonated DLL
  core/              Logging, config, module and section resolution,
                     pattern scanning, memory protection, .pdata parsing
  dumper/            Writes decrypted sections for offline analysis
  mgs4/              Game specific work: the picker and the timing fixes
tools/
  ecf.py             Decrypt, encrypt and edit the game's config files
  rebuild_dump.py    Splice a dump into a copy of the executable
  mksig.py           Derive a minimal unique signature for a function
docs/
  00-findings.md     What is established about the target, with addresses
cmake/               Cross compile toolchain
build.sh             Build entry point
```

## Versioning

Releases run `0.1a` through `0.7a` in alpha, `0.7b` onward in beta, and `1.0r`
at release.

| Suffix | Stage | Meaning |
|---|---|---|
| `a` | Alpha | Features are still being built. Expect breakage. |
| `b` | Beta | Feature complete for the supported framerates. Stabilising. |
| `r` | Release | Verified across a full playthrough. |

The number before the suffix increments once per meaningful chunk of work, not
per commit.

Promotion to beta requires all of:

- No unexplained crashes across a sustained session
- A completed regression pass on cloth, OctoCamo, hair and ragdoll behaviour
- Packaging and an install script

See [CHANGELOG.md](CHANGELOG.md) for what landed in each version.

## Known limits

**300 fps is the hard ceiling.** Character control advances in whole ticks of a
300 Hz counter, so above 300 fps a frame is worth less than a single tick and
the character update would have to be called with nothing to advance. 240 sits
comfortably under this at 1.25 ticks per frame. There is no path past 300
without a different model.

An earlier version of these notes described a value of 128 near the picker's
option table as a maximum framerate cap. That was wrong: it is a platform
identifier used to select which per-platform config value to read. No cap stands
in the way of 240.

**Cutscenes animate at 60** while the game renders at the selected rate, and
cloth in cutscenes animates at 60 with them. The engine offers no interpolation
between cutscene states, so this is inherent to gating that system.

**The headdress and scarf are unverified since 0.8b.** They were originally
credited to the shared task timing correction, which has since been rescoped to
cloth solvers only. That credit was never isolated from the cloth changes that
shipped alongside it, so those two garments may or may not still be correct. If
they are not, the `TaskTimingScope` setting is the first thing to try.

**Naomi's necklace still sways further than it should.** Cosmetic, and much
improved from where it started.

**Stability has had limited testing.** One crash has been seen in normal
gameplay: at 240, breaking scenery in the motorcycle chase could spawn enough
gravel to exhaust an engine buffer pool. 0.9c corrects the spawn rate and
declines new effects before the pool runs out. The chase has since been played
through at 240 without crashing.

Another crash was found and fixed during development: a mid-function redirect
left a callee-saved register holding a stale value, which surfaced as a fault
over a megabyte away in unrelated code, because the bad value propagated
outward until something used it as a pointer.

Most of the other crash dumps produced during development came from replacing
the DLL while the game was still running, which is a development habit rather
than a fault in the mod. If you are iterating on a build, close the game first.

If you do hit a crash, the game writes a dump under `MGS4/crash_dumps/`, and
launching with `PROTON_LOG=1` on Linux captures more detail.

## Game updates

Signatures are tied to the executable's code layout, and the picker's array is
found by content. A game update will likely invalidate the code signatures.

The October 2026 update showed what else an update can move. The engine's frame
timing struct gained a field, which shifted every value the timing fixes read
from it. Those offsets are no longer written down: the struct's address and
every field in it are read out of the instructions that use them at startup,
and then cross-checked against the function that writes them. A layout change
now shows up as a refusal in the log rather than as fixes quietly reading the
wrong value.

Failures are designed to be loud rather than silent. Every lookup logs whether
it found exactly one match, the array's contents are validated before any write,
and a signature that matches in the wrong place is caught by re-validating the
instruction it points at. If an update breaks something, the log will say which
lookup failed rather than the mod misbehaving quietly.

## Maintainers wanted

Once this reaches 1.0r I am looking for people to help keep it working.

The thing that most needs ongoing attention is game updates. Everything the mod
does to code is located by byte signature, so a patch that changes the
executable's layout can invalidate them, and someone then has to find the new
addresses and confirm nothing else moved. That work is not difficult but it does
need doing promptly, and it does not scale well to one person.

Useful things to help with, roughly in order of how much they matter:

- Re-deriving signatures after a game update, and testing that each fix still
  behaves. `tools/mksig.py` generates a signature from a decrypted dump and
  verifies it is unique, so this is more mechanical than it sounds.
- Testing on Windows. Development and testing so far have been on Linux under
  Proton, and while the mod is a plain Windows DLL with nothing platform
  specific in it, that is an assumption rather than a verified fact.
- Testing on hardware and displays other than the one it was written on,
  particularly at framerates between the four the picker offers.
- Playthrough testing. Several problems in the timing work were only found by
  someone noticing that something looked wrong in a specific place, which no
  amount of reading disassembly would have surfaced.
- The systems listed under [Known limits](#known-limits) that have never been
  exercised, notably the OctoCamo jacket, whose solver reported no activity at
  all during testing and may need the same treatment the hair solver did.

`docs/00-findings.md` records what is established about the target and how each
claim was verified, which is the fastest way in. Issues and pull requests are
welcome; if you want to take on the update-tracking role specifically, open an
issue and say so.

## License

MIT. See [LICENSE](LICENSE).
