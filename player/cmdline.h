#pragma once
// The player's command line: what it means, and the arguments that start the player again (on another video, or on
// this one after a settings change). One table of flags serves both, so a restart never mistakes a flag's value
// for the video.
#include <string>
#include <vector>

extern const char* const USAGE;

struct Args {
    enum Mode { Play, Selftest, Check, Uitest, Version, Usage } mode = Play;  // Usage: not understood
    std::string video;               // empty: pick one in a file dialog
    std::string model = "vsr.onnx";  // with --selftest/--check, a bare argument is the model
    bool model_given = false;
    double start = -1;  // --start T; < 0: from the beginning
    bool paused = false;
    int screen = 0;  // --screen N, from 1; 0: the primary display
    std::string collect, engine;  // --collect DIR; --engine full|rtx (developers)
    bool no_vsr = false, no_rtx = false, cpu_decode = false, fullscreen = false, stats = false;
};
Args parse_args(const std::vector<std::string>& argv);

// How this run plays now: kept across a restart without being saved.
struct LiveState {
    bool fullscreen = false, vsr_off = false, pixel_flow = false, cpu_decode = false;
    int screen = 0;  // from 1; 0: let the settings decide
};
// argv without its video, --start/--paused and the flags LiveState describes; then video, then `now`'s flags, then
// --start <start> (when start >= 0) and --paused.
std::vector<std::string> reopen_args(const std::vector<std::string>& argv, const std::string& video,
                                     const LiveState& now, double start = -1, bool paused = false);

// One argument quoted the way the Windows C runtime splits a command line again (_execv and CreateProcess join
// arguments with spaces and quote nothing).
std::string quote_arg(const std::string& a);

int cmdline_selftest();  // part of --uitest; 0 on pass
