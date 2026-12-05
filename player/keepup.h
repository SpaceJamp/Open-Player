#pragma once
// Whether Pixel Flow keeps up with the video, from what --stats already measures. Over a window of at least 10 s
// of playback (not counting the first 5 s after a start or a seek): more than 5% of frames dropped, or Pixel Flow's
// own time per frame above the video's frame interval, means it doesn't, and the player falls back to NVIDIA RTX VSR
// for this video.
struct KeepUp {
    double window_s = 0;  // seconds this window covers
    int frames = 0, dropped = 0;
    double pxf_ms = 0;    // Pixel Flow's mean time per frame in the window
    double frame_ms = 0;  // the video's frame interval (0: unknown)
};
bool should_fall_back(const KeepUp& k);

// Fed the player's once-a-second report; says once per video that Pixel Flow can't keep up.
class KeepUpMeter {
public:
    // serial: the media's seek serial (a change starts afresh); judging: Pixel Flow is what runs, and it plays.
    // shown/dropped: frames this second; vsr_sum/vsr_n: Pixel Flow's milliseconds and runs this second.
    bool report(double now, int serial, bool judging, int shown, int dropped, double vsr_sum, int vsr_n, double fps);
    const KeepUp& window() const { return k_; }  // the window that decided, for the log

private:
    KeepUp k_;
    int serial_ = 0, n_ = 0;
    double from_ = -1, ms_ = 0;  // from_: when this stretch started (a start or a seek)
    bool gave_up_ = false;       // a fall-back (or its notice) never repeats
};
// The playback clock: wall time pulled gently toward the audio clock, which only moves when the sound device takes a
// buffer (~10 ms steps; a frame timed by it lands a refresh early or late on a fast screen, and pans stutter).
// wall: the clock now by wall time; dt: seconds since the last call. More than 0.1 s apart: the audio's value.
double smooth_clock(double wall, double audio, double dt);
int keepup_selftest();  // part of --uitest; 0 on pass
