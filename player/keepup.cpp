#include "keepup.h"

#include <algorithm>
#include <cmath>

#include "check.h"

bool should_fall_back(const KeepUp& k) {
    const int all = k.frames + k.dropped;
    if (k.window_s < 10 || all <= 0) return false;
    return k.dropped > 0.05 * all || (k.frame_ms > 0 && k.pxf_ms > k.frame_ms);
}

bool KeepUpMeter::report(double now, int serial, bool judging, int shown, int dropped, double vsr_sum, int vsr_n,
                         double fps) {
    if (serial != serial_ || from_ < 0) serial_ = serial, from_ = now, k_ = {}, ms_ = 0, n_ = 0;
    if (now - from_ < 5) {  // catching up after a start or a seek: not counted
        k_ = {}, ms_ = 0, n_ = 0;
        return false;
    }
    if (!judging || gave_up_) return false;
    k_.window_s += 1, k_.frames += shown, k_.dropped += dropped;
    ms_ += vsr_sum, n_ += vsr_n;
    k_.pxf_ms = n_ ? ms_ / n_ : 0;
    k_.frame_ms = fps > 0 ? 1000 / fps : 0;
    if (should_fall_back(k_)) return gave_up_ = true;
    if (k_.window_s >= 10) k_ = {}, ms_ = 0, n_ = 0;  // judged a full window: the next one starts afresh
    return false;
}

double smooth_clock(double wall, double audio, double dt) {
    const double err = audio - wall;
    if (std::fabs(err) > 0.1) return audio;
    return wall + err * std::min(1.0, dt / 0.5);  // pulled toward the audio over ~0.5 s: its steps average out
}

int keepup_selftest() {
    int fails = 0;
    KeepUp k{10, 280, 20, 20, 33.3};
    check(should_fall_back(k));  // 20 of 300 frames dropped (6.7%)
    k.dropped = 12, k.frames = 288;
    check(!should_fall_back(k));  // 4%, and 20 ms per frame against 33 ms: keeps up
    k.dropped = 0, k.frames = 300, k.pxf_ms = 40;
    check(should_fall_back(k));  // nothing dropped yet, but 40 ms per frame at 30 fps can't last
    k.window_s = 5;
    check(!should_fall_back(k));  // too short a window to judge
    check(!should_fall_back({10, 0, 0, 40, 33.3}));   // no frames (paused): nothing to judge
    check(!should_fall_back({10, 300, 0, 40, 0}));    // frame rate unknown: only drops count

    // the meter: 30 fps with 3 of 30 frames dropped every second
    auto second = [](KeepUpMeter& m, double t, int serial) { return m.report(t, serial, true, 27, 3, 27 * 20.0, 27, 30); };
    KeepUpMeter m;
    bool fell = false;
    for (int t = 0; t < 14 && !fell; t++) fell = second(m, t, 0);
    check(!fell);  // the first 5 s don't count, so 10 counted seconds aren't there yet at 14 s
    check(second(m, 14, 0) && m.window().window_s == 10 && m.window().dropped == 30);
    check(!second(m, 30, 0));  // once per video
    KeepUpMeter seek;
    for (int t = 0; t < 12; t++) second(seek, t, 0);
    for (int t = 12; t < 26; t++) check(!second(seek, t, 1));  // a seek starts afresh, its first 5 s again uncounted
    KeepUpMeter rtx;
    for (int t = 0; t < 30; t++) check(!rtx.report(t, 0, false, 27, 3, 0, 0, 30));  // RTX VSR runs: nothing judged

    // an audio clock that moves in 10 ms steps, read every 1 ms: the smoothed clock advances evenly
    double c = 0, worst = 0;
    for (int i = 1; i <= 5000; i++) {
        double t = i / 1000.0, before = c;
        c = smooth_clock(c + 0.001, std::floor(t * 100) / 100, 0.001);
        if (i > 2000) worst = std::fmax(worst, std::fabs(c - before - 0.001));
    }
    check(worst < 0.0001);
    check(smooth_clock(0, 1, 0.001) == 1);  // far off (a seek, a long stall): jump to the audio
    return fails ? 1 : 0;
}
