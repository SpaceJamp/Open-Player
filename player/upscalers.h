#pragma once
// The two upscalers, Pixel Flow (vsr.h) and NVIDIA RTX VSR (rtx_vsr.h), planned for one video on one screen: which
// can run here, which runs now, and the frame buffers between the decoder and them.
#include <string>

#include "kernels.h"
#include "settings.h"
#include "trt_loader.h"
#include "vsr.h"
#ifdef HAVE_RTX_VSR
#include "rtx_vsr.h"
#endif

class Upscalers {
public:
    Upscalers() = default;
    Upscalers(const Upscalers&) = delete;
    Upscalers& operator=(const Upscalers&) = delete;
    ~Upscalers();

    // Plans a w x h video for a screen_w x screen_h screen (0: unknown) and opens what runs first: NVIDIA RTX VSR,
    // or Pixel Flow when want_rtx is false and it can run. on: upscaling starts on. Logs what it found.
    // false: out of GPU memory.
    // saved_choice: the upscaler chosen in settings, which V turns back on when it starts off
    bool open(int w, int h, int screen_w, int screen_h, const std::string& model, const EngineProbe& probe, bool on,
              bool want_rtx, cudaStream_t st, Upscaler saved_choice);

    // the plan (fixed after open)
    int w = 0, h = 0;          // the video
    int nw = 0, nh = 0, s = 1;  // the network's input (the video shrunk to land on the screen) and its factor
    bool worth_it = false;      // the video doesn't fill the screen already: upscaling it is worth it
    bool have_pxf = false;      // Pixel Flow runs here
    // now
    bool on = false;   // upscaling is on
    bool rtx = false;  // ... with NVIDIA RTX VSR (else Pixel Flow)
    Upscaler chosen = Upscaler::Rtx;  // what V turns back on

    bool can_upscale() const;      // either one runs (RTX VSR once it has opened)
    bool rtx_available() const;    // RTX VSR runs, or hasn't been tried yet (it opens on first use)
    Upscaler current() const;      // Off, Rtx or PixelFlow
    std::string pxf_why() const;   // why Pixel Flow can't run here; "" when it can
    std::string why_none() const;  // why neither can run here; "" when one can
    std::string describe() const;  // the info overlay's line: "Pixel Flow 2x, 1920x1080 -> 3840x2160"
    std::string rtx_line() const;  // "NVIDIA RTX VSR: ..." for About and the log

    // Switches live to u (Off, Rtx or PixelFlow); when u can't run here, the other one if it can. "" or why not.
    std::string set(Upscaler u);
    __half* frame();  // where the next decoded frame goes: planar fp16 RGB, w x h
    // The picture for frame() (upscaled when on): valid until the next run(). reset: a new shot or a seek.
    const __half* run(bool reset, int& out_w, int& out_h);
    void save_cache() { vsr_.save_cache(); }

private:
    void open_rtx();  // once, on first use

    std::string model_;
    EngineProbe probe_;
    cudaStream_t st_ = nullptr;
    bool model_there_ = false, shrink_ = false, rtx_tried_ = false, rtx_ok_ = false;
    __half *full_ = nullptr, *plain_ = nullptr;  // the full-size frame when it is shrunk first; the frame without Pixel Flow
    Vsr vsr_;
#ifdef HAVE_RTX_VSR
    RtxVsr rtx_vsr_;
#endif
};
