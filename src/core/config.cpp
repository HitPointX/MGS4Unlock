#include "core/config.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <cstdlib>
#include <string>
#include <string_view>

#include "core/log.h"

namespace
{
    config::Settings g_settings;
    std::filesystem::path g_file;
    std::filesystem::path g_directory;
    std::filesystem::file_time_type g_lastWrite{};

    constexpr const char* kDefaultFile = R"(; MGS4Unlock configuration.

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
)";

    std::string_view Trim(std::string_view text)
    {
        const auto notSpace = [](char c) { return !std::isspace(static_cast<unsigned char>(c)); };
        const auto begin = std::find_if(text.begin(), text.end(), notSpace);
        const auto end = std::find_if(text.rbegin(), text.rend(), notSpace).base();
        return begin < end ? std::string_view(&*begin, static_cast<size_t>(end - begin))
                           : std::string_view{};
    }

    bool ParseInt(std::string_view text, int& out)
    {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size();
    }

    // Parses up to N comma-separated integers, reporting how many were read.
    // Any malformed entry rejects the whole list, so a typo leaves the defaults
    // in place rather than half-applying.
    template <size_t N>
    bool ParseIntList(std::string_view text, std::array<int, N>& out, size_t& outCount)
    {
        size_t count = 0;
        size_t start = 0;

        while (start <= text.size())
        {
            const size_t comma = text.find(',', start);
            const size_t end = comma == std::string_view::npos ? text.size() : comma;

            if (count >= N)
                return false;
            if (!ParseInt(Trim(text.substr(start, end - start)), out[count]))
                return false;
            ++count;

            if (comma == std::string_view::npos)
                break;
            start = comma + 1;
        }

        outCount = count;
        return count > 0;
    }

    bool ParseBool(std::string_view text, bool& out)
    {
        std::string lowered(text);
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        if (lowered == "true" || lowered == "1" || lowered == "yes")
        {
            out = true;
            return true;
        }
        if (lowered == "false" || lowered == "0" || lowered == "no")
        {
            out = false;
            return true;
        }
        return false;
    }
} // namespace

const std::filesystem::path& config::Directory()
{
    return g_directory;
}

bool config::Reload()
{
    if (g_file.empty())
        return false;

    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(g_file, ec);
    if (ec || stamp == g_lastWrite)
        return false;

    logging::Info("config: reloading, the file changed on disk");
    Load(g_file);
    return true;
}

void config::Load(const std::filesystem::path& file)
{
    g_file = file;
    g_directory = file.parent_path();

    std::error_code stampError;
    if (const auto stamp = std::filesystem::last_write_time(file, stampError); !stampError)
        g_lastWrite = stamp;

    std::ifstream in(file);
    if (!in)
    {
        std::ofstream out(file);
        if (out)
        {
            out << kDefaultFile;
            logging::Info("config: no ini found, wrote defaults to {}", narrow(file.wstring()));
        }
        else
        {
            logging::Warn("config: could not read or create {}, using defaults",
                      narrow(file.wstring()));
        }
        return;
    }

    std::string line;
    while (std::getline(in, line))
    {
        const std::string_view trimmed = Trim(line);
        if (trimmed.empty() || trimmed.front() == ';' || trimmed.front() == '#' ||
            trimmed.front() == '[')
            continue;

        const size_t equals = trimmed.find('=');
        if (equals == std::string_view::npos)
            continue;

        const std::string_view key = Trim(trimmed.substr(0, equals));
        const std::string_view value = Trim(trimmed.substr(equals + 1));

        if (key == "PickerValues")
        {
            std::array<int, kMaxPickerValues> parsed{};
            size_t count = 0;
            if (ParseIntList(value, parsed, count) && count >= 1)
            {
                // Sorted so the menu always reads in ascending order regardless
                // of how they were written in the ini.
                std::sort(parsed.begin(), parsed.begin() + count);
                g_settings.pickerValues = parsed;
                g_settings.pickerValueCount = count;
            }
            else
            {
                logging::Warn("config: PickerValues needs 1 to {} numbers: '{}'", kMaxPickerValues,
                              value);
            }
        }
        else if (key == "TargetFramerate")
        {
            if (!ParseInt(value, g_settings.targetFramerate))
                logging::Warn("config: TargetFramerate is not a number: '{}'", value);
        }
        else if (key == "PatchPicker")
        {
            if (!ParseBool(value, g_settings.patchPicker))
                logging::Warn("config: PatchPicker is not a boolean: '{}'", value);
        }
        else if (key == "GateCutscenes")
        {
            if (!ParseBool(value, g_settings.gateCutscenes))
                logging::Warn("config: GateCutscenes is not a boolean: '{}'", value);
        }
        else if (key == "FreezeSolver")
        {
            std::string lowered(value);
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            using Solver = Settings::Solver;
            if (lowered == "none")
                g_settings.freezeSolver = Solver::None;
            else if (lowered == "clothmanager")
                g_settings.freezeSolver = Solver::ClothManager;
            else if (lowered == "clothproducer")
                g_settings.freezeSolver = Solver::ClothProducer;
            else if (lowered == "hair")
                g_settings.freezeSolver = Solver::Hair;
            else if (lowered == "jacket")
                g_settings.freezeSolver = Solver::Jacket;
            else if (lowered == "physics")
                g_settings.freezeSolver = Solver::Physics;
            else if (lowered == "wind")
                g_settings.freezeSolver = Solver::Wind;
            else if (lowered == "othercloth")
                g_settings.freezeSolver = Solver::OtherCloth;
            else
                logging::Warn("config: FreezeSolver does not name a solver: '{}'", value);

            if (g_settings.freezeSolver != Solver::None)
                logging::Warn("config: FreezeSolver is set to '{}'; this is a diagnostic and "
                              "leaves that solver frozen",
                              lowered);
        }
        else if (key == "FixActionTimers")
        {
            if (!ParseBool(value, g_settings.fixActionTimers))
                logging::Warn("config: FixActionTimers is not a boolean: '{}'", value);
        }
        else if (key == "GateMashInput")
        {
            if (!ParseBool(value, g_settings.gateMashInput))
                logging::Warn("config: GateMashInput is not a boolean: '{}'", value);
        }
        else if (key == "FixPhysicsTiming")
        {
            if (!ParseBool(value, g_settings.fixPhysicsTiming))
                logging::Warn("config: FixPhysicsTiming is not a boolean: '{}'", value);
        }
        else if (key == "GateDebris")
        {
            if (!ParseBool(value, g_settings.gateDebris))
                logging::Warn("config: GateDebris is not a boolean: '{}'", value);
        }
        else if (key == "GateSignalInterceptor")
        {
            if (!ParseBool(value, g_settings.gateSignalInterceptor))
                logging::Warn("config: GateSignalInterceptor is not a boolean: '{}'", value);
        }
        else if (key == "GateWind")
        {
            if (!ParseBool(value, g_settings.gateWind))
                logging::Warn("config: GateWind is not a boolean: '{}'", value);
        }
        else if (key == "DumpHairInstance")
        {
            if (!ParseBool(value, g_settings.dumpHairInstance))
                logging::Warn("config: DumpHairInstance is not a boolean: '{}'", value);
        }
        else if (key == "HairClampSubsteps")
        {
            if (!ParseBool(value, g_settings.hairClampSubsteps))
                logging::Warn("config: HairClampSubsteps is not a boolean: '{}'", value);
        }
        else if (key == "FixCameraTurnRate")
        {
            if (!ParseBool(value, g_settings.fixCameraTurnRate))
                logging::Warn("config: FixCameraTurnRate is not a boolean: '{}'", value);
        }
        else if (key == "FixCharacterTiming")
        {
            if (!ParseBool(value, g_settings.fixCharacterTiming))
                logging::Warn("config: FixCharacterTiming is not a boolean: '{}'", value);
        }
        else if (key == "ClothMode")
        {
            std::string lowered(value);
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lowered == "gate")
                g_settings.clothMode = Settings::ClothMode::Gate;
            else if (lowered == "delta")
                g_settings.clothMode = Settings::ClothMode::Delta;
            else
                logging::Warn("config: ClothMode must be gate or delta: '{}'", value);
        }
        else if (key == "DirectClothTiming")
        {
            std::string lowered(value);
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lowered == "gate")
                g_settings.directClothTiming = Settings::DirectClothTiming::Gate;
            else if (lowered == "delta")
                g_settings.directClothTiming = Settings::DirectClothTiming::Delta;
            else if (lowered == "stock")
                g_settings.directClothTiming = Settings::DirectClothTiming::Stock;
            else
                logging::Warn("config: DirectClothTiming must be gate, delta or stock: '{}'",
                              value);
        }
        else if (key == "HairFollowsFrameTime")
        {
            if (!ParseBool(value, g_settings.hairFollowsFrameTime))
                logging::Warn("config: HairFollowsFrameTime is not a boolean: '{}'", value);
        }
        else if (key == "ProbeTaskCaller")
        {
            const std::string text(value);
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(text.c_str(), &end, 16);
            if (end == text.c_str() || (end && *end != '\0'))
                logging::Warn("config: ProbeTaskCaller is not a hex address: '{}'", value);
            else
                g_settings.probeTaskCaller =
                    parsed >= 0x140000000ull ? static_cast<uintptr_t>(parsed - 0x140000000ull)
                                             : static_cast<uintptr_t>(parsed);
        }
        else if (key == "MotionTrace")
        {
            if (!ParseBool(value, g_settings.motionTrace))
                logging::Warn("config: MotionTrace is not a boolean: '{}'", value);
        }
        else if (key == "WatchAddress")
        {
            const std::string text(value);
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(text.c_str(), &end, 16);
            if (end == text.c_str() || (end && *end != '\0'))
                logging::Warn("config: WatchAddress is not a hex address: '{}'", value);
            else
                g_settings.watchAddress = static_cast<uintptr_t>(parsed);
        }
        else if (key == "HairFollowsCutscene")
        {
            if (!ParseBool(value, g_settings.hairFollowsCutscene))
                logging::Warn("config: HairFollowsCutscene is not a boolean: '{}'", value);
        }
        else if (key == "HairHoldPose")
        {
            if (!ParseBool(value, g_settings.hairHoldPose))
                logging::Warn("config: HairHoldPose is not a boolean: '{}'", value);
        }
        else if (key == "OtherClothOnTicks")
        {
            if (!ParseBool(value, g_settings.otherClothOnTicks))
                logging::Warn("config: OtherClothOnTicks is not a boolean: '{}'", value);
        }
        else if (key == "OtherClothFollowsFrameTime")
        {
            if (!ParseBool(value, g_settings.otherClothFollowsFrameTime))
                logging::Warn("config: OtherClothFollowsFrameTime is not a boolean: '{}'", value);
        }
        else if (key == "ClothHoldPose")
        {
            if (!ParseBool(value, g_settings.clothHoldPose))
                logging::Warn("config: ClothHoldPose is not a boolean: '{}'", value);
        }
        else if (key == "BandanaFollowsCutscene")
        {
            if (!ParseBool(value, g_settings.bandanaFollowsCutscene))
                logging::Warn("config: BandanaFollowsCutscene is not a boolean: '{}'", value);
        }
        else if (key == "ClothFollowsCutscene")
        {
            if (!ParseBool(value, g_settings.clothFollowsCutscene))
                logging::Warn("config: ClothFollowsCutscene is not a boolean: '{}'", value);
        }
        else if (key == "SubstituteTaskTiming")
        {
            if (!ParseBool(value, g_settings.substituteTaskTiming))
                logging::Warn("config: SubstituteTaskTiming is not a boolean: '{}'", value);
        }
        else if (key == "TaskTimingScope")
        {
            std::string lowered(value);
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lowered == "cloth")
                g_settings.taskTimingScope = Settings::TaskTimingScope::Cloth;
            else if (lowered == "all")
                g_settings.taskTimingScope = Settings::TaskTimingScope::All;
            else
                logging::Warn("config: TaskTimingScope must be cloth or all: '{}'", value);
        }
        else if (key == "ExcludeJacketFromTaskTiming")
        {
            if (!ParseBool(value, g_settings.excludeJacketFromTaskTiming))
                logging::Warn("config: ExcludeJacketFromTaskTiming is not a boolean: '{}'", value);
        }
        else if (key == "HairFixedStep")
        {
            if (!ParseBool(value, g_settings.hairFixedStep))
                logging::Warn("config: HairFixedStep is not a boolean: '{}'", value);
        }
        else if (key == "HairFixedStepChainCount")
        {
            if (!ParseInt(value, g_settings.hairFixedStepChainCount))
                logging::Warn("config: HairFixedStepChainCount is not a number: '{}'", value);
        }
        else if (key == "GateCloth")
        {
            if (!ParseBool(value, g_settings.gateCloth))
                logging::Warn("config: GateCloth is not a boolean: '{}'", value);
        }
        else if (key == "ClothPublishOnSkip")
        {
            if (!ParseBool(value, g_settings.clothPublishOnSkip))
                logging::Warn("config: ClothPublishOnSkip is not a boolean: '{}'", value);
        }
        else if (key == "ClothDiagnostics")
        {
            if (!ParseBool(value, g_settings.clothDiagnostics))
                logging::Warn("config: ClothDiagnostics is not a boolean: '{}'", value);
        }
        else if (key == "SurveyIntervalSeconds")
        {
            int parsed = 0;
            if (ParseInt(value, parsed) && parsed >= 1)
                g_settings.surveyIntervalSeconds = static_cast<unsigned>(parsed);
            else
                logging::Warn("config: SurveyIntervalSeconds must be 1 or more: '{}'", value);
        }
        else if (key == "DumpSections")
        {
            if (!ParseBool(value, g_settings.dumpSections))
                logging::Warn("config: DumpSections is not a boolean: '{}'", value);
        }
        else if (key == "UnpackTimeoutMs")
        {
            int parsed = 0;
            if (ParseInt(value, parsed) && parsed >= 0)
                g_settings.unpackTimeoutMs = static_cast<unsigned>(parsed);
            else
                logging::Warn("config: UnpackTimeoutMs is not a positive number: '{}'", value);
        }
    }

    logging::Info("config: loaded {}", narrow(file.wstring()));
}

const config::Settings& config::Get()
{
    return g_settings;
}
