#include "upscalers.h"

#include <cmath>
#include <cstdio>
#include <filesystem>

Upscalers::~Upscalers() {
    cudaFree(full_);
    cudaFree(plain_);
}

bool Upscalers::open(int vw, int vh, int screen_w, int screen_h, const std::string& model, const EngineProbe& probe,
                     bool start_on, bool want_rtx, cudaStream_t st, Upscaler saved_choice) {
    w = vw, h = vh, model_ = model, probe_ = probe, st_ = st;
    // Like RTX VSR: only upscale video smaller than the screen in both directions. A 4K video on a 4K screen,
    // including 3840x1608 widescreen, would be blown up to 8K (7 fps on an RTX 5080) just to be shrunk back.
    worth_it = !screen_h || (w < screen_w && h < screen_h);
    // when the network's fixed factor would overshoot the screen (1440p x2 = 5K on a 4K screen), shrink the
    // video first so the output lands exactly on it: 2560x1440 -> 1920x1080 -> 3840x2160. Gives up a little
    // source detail for 25 ms per frame instead of 46 (which dropped 1440p30 to 18 fps with the standard model).
    // The plan uses Pixel Flow's factor, or 2x without a model (RTX VSR follows the same plan).
    int ms = worth_it ? Vsr::model_scale(model) : 0;
    if (worth_it && ms <= 0) ms = 2;
    nw = w, nh = h;
    if (ms > 0 && screen_h && (w * ms > screen_w || h * ms > screen_h)) {
        double k = std::fmin((double)screen_w / (w * ms), (double)screen_h / (h * ms));
        nw = (int)std::lround(w * k) & ~1, nh = (int)std::lround(h * k) & ~1;
        fprintf(stderr, "VSR: shrinking %dx%d to %dx%d first, so %dx lands on the %dx%d screen\n", w, h, nw, nh, ms,
                screen_w, screen_h);
    }
    // Pixel Flow: needs your own trained model and a TensorRT. Nobody gets a model with the player.
    model_there_ = std::filesystem::exists(std::filesystem::u8path(model));
    have_pxf = worth_it && model_there_ && probe.engine != Engine::None &&
               vsr_.open(model, nw, nh, st, probe.engine, probe.rtx_minor);
    shrink_ = have_pxf && (nw != w || nh != h);
    if (shrink_ && cudaMalloc(&full_, 3ull * w * h * 2)) return false;
    if (!have_pxf && cudaMalloc(&plain_, 3ull * w * h * 2)) return false;
    if (!worth_it) fprintf(stderr, "VSR off: the video (%dx%d) already fills the screen (%dx%d)\n", w, h, screen_w, screen_h);
    else if (!have_pxf) fprintf(stderr, "%s\n", pxf_why().c_str());
    s = have_pxf ? vsr_.scale() : worth_it ? ms : 1;
    // NVIDIA RTX VSR goes first on Windows, and whenever Pixel Flow can't run; else it opens on first use
    if (worth_it && start_on && (want_rtx || !have_pxf)) open_rtx();
    fprintf(stderr, "%s\n", rtx_line().c_str());
    rtx = rtx_ok_;
    on = start_on && can_upscale();
    if (can_upscale())
        fprintf(stderr, "VSR: %s\n", !on ? "off" : rtx ? "NVIDIA RTX Video Super Resolution" : "Pixel Flow");
    chosen = on ? current() : saved_choice != Upscaler::Off ? saved_choice : Upscaler::Rtx;
#ifndef HAVE_RTX_VSR
    if (chosen == Upscaler::Rtx) chosen = Upscaler::PixelFlow;  // this build has no RTX VSR: no false warning
#endif
    return true;
}

void Upscalers::open_rtx() {
#ifdef HAVE_RTX_VSR
    if (!rtx_tried_) rtx_tried_ = true, rtx_ok_ = rtx_vsr_.open(w, h, nw * s, nh * s, st_);
#endif
}

bool Upscalers::can_upscale() const { return have_pxf || rtx_ok_; }

bool Upscalers::rtx_available() const {
#ifdef HAVE_RTX_VSR
    return worth_it && (!rtx_tried_ || rtx_ok_);
#else
    return false;
#endif
}

Upscaler Upscalers::current() const { return !on ? Upscaler::Off : rtx ? Upscaler::Rtx : Upscaler::PixelFlow; }

std::string Upscalers::pxf_why() const {
    if (have_pxf) return "";
    if (!model_there_) return "No Pixel Flow model: train your own (vsr.onnx)";
    if (probe_.engine == Engine::None) return "Pixel Flow needs TensorRT for RTX: Download in Settings > Upscaling";
    return "Pixel Flow couldn't load the model (see the log)";
}

std::string Upscalers::why_none() const {
    if (!worth_it) return "the video already fills the screen";
    if (!have_pxf && !rtx_available()) return "NVIDIA RTX VSR isn't available here. " + pxf_why();
    return "";
}

std::string Upscalers::describe() const {
    auto dims = [](int a, int b) { return std::to_string(a) + "x" + std::to_string(b); };
    if (!can_upscale()) return worth_it ? "none" : "off (fills screen)";
    if (!on && !have_pxf) return "off";
    if (rtx) return "NVIDIA RTX, " + dims(w, h) + " -> " + dims(nw * s, nh * s);  // full-size in
    return "Pixel Flow " + std::to_string(s) + "x, " + dims(nw, nh) + " -> " + dims(nw * s, nh * s) +
           (shrink_ ? " (shrunk from " + dims(w, h) + ")" : "");
}

std::string Upscalers::rtx_line() const { return rtx_vsr_line(rtx_tried_, rtx_ok_); }

std::string Upscalers::set(Upscaler u) {
    std::string why;
    if (u == Upscaler::Rtx) {
        open_rtx();
        if (!rtx_ok_) why = "NVIDIA RTX isn't available on this GPU or driver";
    } else if (u == Upscaler::PixelFlow && !have_pxf) {
        why = pxf_why();
        open_rtx();  // the fallback
    }
    if (!why.empty())
        u = u == Upscaler::Rtx && have_pxf ? Upscaler::PixelFlow : u == Upscaler::PixelFlow && rtx_ok_ ? Upscaler::Rtx
                                                                                                     : Upscaler::Off;
    if (u != Upscaler::Off) chosen = u;
    on = u != Upscaler::Off, rtx = u == Upscaler::Rtx;
    return why;
}

__half* Upscalers::frame() { return shrink_ ? full_ : have_pxf ? vsr_.input() : plain_; }

const __half* Upscalers::run(bool reset, int& out_w, int& out_h) {
    out_w = w, out_h = h;
#ifdef HAVE_RTX_VSR
    if (on && rtx) {
        if (const __half* out = rtx_vsr_.run(frame())) return out_w = nw * s, out_h = nh * s, out;  // full-size in
        rtx_ok_ = rtx = false;  // NVIDIA's upscaler failed: Pixel Flow from here on, if any
        chosen = Upscaler::PixelFlow;
        on = have_pxf;
        fprintf(stderr, have_pxf ? "VSR: NVIDIA RTX failed, switching to Pixel Flow\n"
                                 : "VSR: NVIDIA RTX failed, playing without upscaling\n");
    }
#endif
    if (!on) return frame();
    if (shrink_) shrink_rgb(full_, w, h, vsr_.input(), nw, nh, st_);
    out_w = nw * s, out_h = nh * s;
    return vsr_.run(reset);
}
