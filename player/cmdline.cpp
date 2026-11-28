#include "cmdline.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "check.h"

const char* const USAGE =
    "usage: open-player [video] [--model vsr.onnx] [--no-vsr] [--no-rtx] [--stats] [--screen N] [--fullscreen]\n"
    "no video (or double-clicked): pick one in a file dialog; cancel quits\n"
    "--no-rtx: on Windows, upscale with Pixel Flow (our model) instead of NVIDIA RTX VSR\n"
    "--cpu-decode: decode on the CPU instead of NVDEC (upscaling stays on the GPU)\n"
    "--start T [--paused]: start T seconds in (paused); the player reopens itself this way after a settings change\n"
    "--collect DIR: on Windows with RTX VSR, save clips and their RTX upscale to DIR for train.py --pairs (2 GB cap)\n"
    "--screen N: play on monitor N (1 = first; --check lists them); upscaling is planned for that monitor\n"
    "--engine full|rtx: run Pixel Flow on this TensorRT even when the other is there (developers)\n"
    "       open-player --selftest [vsr.onnx]   compare the TensorRT engine against PyTorch\n"
    "       open-player --check [vsr.onnx]      test each part of the setup on its own\n"
    "--stats: print a JSON line of timings every second\n"
    "keys:  space pause | left/right seek 5s | up/down volume | v VSR on/off | f or double-click fullscreen\n"
    "       click the bar at the bottom to seek | q quit\n";

namespace {
struct Flag {
    const char* name;
    bool takes_value;
    bool live;  // describes how this run plays now: a restart drops it and writes LiveState instead
};
const Flag FLAGS[] = {
    {"--model", true, false},     {"--start", true, true},       {"--paused", false, true},
    {"--screen", true, true},     {"--collect", true, false},    {"--engine", true, false},
    {"--no-vsr", false, true},    {"--no-rtx", false, true},     {"--cpu-decode", false, true},
    {"--fullscreen", false, true}, {"--stats", false, false},    {"--selftest", false, false},
    {"--check", false, false},    {"--uitest", false, false},    {"--version", false, false},
};

const Flag* find_flag(const std::string& a) {
    for (const Flag& f : FLAGS)
        if (a == f.name) return &f;
    return nullptr;
}
}  // namespace

Args parse_args(const std::vector<std::string>& argv) {
    Args a;
    for (size_t i = 1; i < argv.size(); i++) {
        const std::string& s = argv[i];
        const Flag* f = find_flag(s);
        if (!f) {
            if (s.empty() || s[0] != '-') {
                if (a.mode == Args::Selftest || a.mode == Args::Check) a.model = s, a.model_given = true;
                else a.video = s;
                continue;
            }
            a.mode = Args::Usage;
            return a;
        }
        if (f->takes_value && i + 1 == argv.size()) {
            a.mode = Args::Usage;
            return a;
        }
        const std::string v = f->takes_value ? argv[++i] : "";
        if (s == "--model") a.model = v, a.model_given = true;
        else if (s == "--start") a.start = std::max(0.0, atof(v.c_str()));
        else if (s == "--paused") a.paused = true;
        else if (s == "--screen") a.screen = atoi(v.c_str());
        else if (s == "--collect") a.collect = v;
        else if (s == "--engine") a.engine = v;
        else if (s == "--no-vsr") a.no_vsr = true;
        else if (s == "--no-rtx") a.no_rtx = true;
        else if (s == "--cpu-decode") a.cpu_decode = true;
        else if (s == "--fullscreen") a.fullscreen = true;
        else if (s == "--stats") a.stats = true;
        else if (s == "--selftest") a.mode = Args::Selftest;
        else if (s == "--check") a.mode = Args::Check;
        else if (s == "--uitest") return a.mode = Args::Uitest, a;
        else if (s == "--version") return a.mode = Args::Version, a;
    }
    return a;
}

std::vector<std::string> reopen_args(const std::vector<std::string>& argv, const std::string& video,
                                     const LiveState& now, double start, bool paused) {
    std::vector<std::string> out;
    bool video_placed = false;
    for (size_t i = 0; i < argv.size(); i++) {
        const Flag* f = i ? find_flag(argv[i]) : nullptr;
        if (f && f->live) {
            i += f->takes_value;
            continue;
        }
        if (i && !f && (argv[i].empty() || argv[i][0] != '-')) {  // the video: replaced where it was
            if (!video_placed) out.push_back(video), video_placed = true;
            continue;
        }
        out.push_back(argv[i]);
        if (f && f->takes_value && i + 1 < argv.size()) out.push_back(argv[++i]);
    }
    if (!video_placed) out.push_back(video);
    if (now.fullscreen) out.push_back("--fullscreen");
    if (now.vsr_off) out.push_back("--no-vsr");
    else if (now.pixel_flow) out.push_back("--no-rtx");
    if (now.cpu_decode) out.push_back("--cpu-decode");
    if (now.screen > 0) out.insert(out.end(), {"--screen", std::to_string(now.screen)});
    if (start >= 0) {
        char t[32];
        snprintf(t, sizeof t, "%.3f", start);  // ms: %g would round to whole seconds after 2.8 h
        out.insert(out.end(), {"--start", t});
    }
    if (paused) out.push_back("--paused");
    return out;
}

std::string quote_arg(const std::string& a) {
    if (!a.empty() && a.find_first_of(" \t\n\v\"") == std::string::npos) return a;
    std::string out = "\"";
    for (size_t i = 0;; i++) {
        size_t slashes = 0;
        while (i < a.size() && a[i] == '\\') i++, slashes++;
        if (i == a.size()) {  // backslashes before the closing quote must not escape it
            out.append(slashes * 2, '\\');
            break;
        }
        if (a[i] == '"') out.append(slashes * 2 + 1, '\\');
        else out.append(slashes, '\\');
        out += a[i];
    }
    return out + '"';
}

int cmdline_selftest() {
    int fails = 0;
    using V = std::vector<std::string>;
    // parsing: values are taken as values, never as the video
    Args a = parse_args({"open-player", "--engine", "rtx", "--model", "m.onnx", "a.mkv", "--screen", "2", "--start", "-3"});
    check(a.mode == Args::Play && a.engine == "rtx" && a.model == "m.onnx" && a.model_given && a.video == "a.mkv" &&
          a.screen == 2 && a.start == 0);
    check(parse_args({"open-player", "--selftest", "x.onnx"}).model == "x.onnx");
    check(parse_args({"open-player", "--bogus"}).mode == Args::Usage && parse_args({"open-player", "--model"}).mode == Args::Usage);
    check(parse_args({"open-player", "--uitest", "--bogus"}).mode == Args::Uitest);

    // a restart keeps the flags that aren't about how it plays now, their values included
    check(reopen_args({"open-player", "--model", "m.onnx", "a.mkv", "--screen", "2"}, "/x/My Movie (2012).mkv", {}) ==
          (V{"open-player", "--model", "m.onnx", "/x/My Movie (2012).mkv"}));
    check(reopen_args({"open-player", "--collect", "pairs", "a.mkv"}, "/b.mp4", {}) ==
          (V{"open-player", "--collect", "pairs", "/b.mp4"}));
    check(reopen_args({"open-player", "--engine", "rtx", "a.mkv"}, "/b.mp4", {}) == (V{"open-player", "--engine", "rtx", "/b.mp4"}));
    check(reopen_args({"open-player"}, "/b.mp4", {}) == (V{"open-player", "/b.mp4"}));  // started with a dialog
    // ...and replaces the ones that are with how it plays now: fullscreen, VSR off or Pixel Flow, the monitor
    check(reopen_args({"open-player", "--screen", "2", "--no-rtx", "a.mkv", "--start", "3", "--paused"},
                      "/x/My Movie (2012) \xc3\xa9.mkv", {}, 61.5) ==
          (V{"open-player", "/x/My Movie (2012) \xc3\xa9.mkv", "--start", "61.500"}));
    check(reopen_args({"open-player", "--fullscreen", "a.mkv"}, "a.mkv", {true, false, true, true, 2}, 0, true) ==
          (V{"open-player", "a.mkv", "--fullscreen", "--no-rtx", "--cpu-decode", "--screen", "2", "--start", "0.000", "--paused"}));
    check(reopen_args({"open-player", "--cpu-decode", "--no-vsr", "a.mkv"}, "a.mkv", {false, true, true, false, 0}, 1) ==
          (V{"open-player", "a.mkv", "--no-vsr", "--start", "1.000"}));  // off wins over the upscaler

    check(quote_arg("plain.mkv") == "plain.mkv" && quote_arg("") == "\"\"");
    check(quote_arg("C:\\Videos\\My Movie (2012).mkv") == "\"C:\\Videos\\My Movie (2012).mkv\"");
    check(quote_arg("C:\\dir with space\\") == "\"C:\\dir with space\\\\\"");  // trailing backslash doubled
    check(quote_arg("say \"hi\"") == "\"say \\\"hi\\\"\"");
    return fails ? 1 : 0;
}
