#pragma once
// TensorRT for RTX, seen from the rest of the player. Its SDK's headers share names and the nvinfer1 namespace with
// the full TensorRT, so only trt_rtx.cpp includes them, once per supported version, each
// copy under its own renamed namespace; everything here is plain C++ the player can include anywhere.
#include <memory>
#include <string>

#include "trt_rtx_versions.h"  // generated: TRT_RTX_EACH(X) calls X(minor) per SDK compiled in, newest first

// Pixel Flow's network on one TensorRT (the full one or TensorRT for RTX), built (or loaded from its plan) for one
// input size.
struct PixelFlowEngine {
    virtual ~PixelFlowEngine() = default;
    // planar fp16 RGB on the GPU: cur/prev 3 x h x w, prev_hr and out 3 x h*scale x w*scale; stream: a cudaStream_t
    virtual bool infer(const void* cur, const void* prev, const void* prev_hr, void* out, void* stream) = 0;
    virtual void save_cache() = 0;  // keeps the kernels compiled for this GPU for the next start (<plan>.jit)
};

#define TRT_RTX_DECLARE(m)                                                                                       \
    int trt_rtx_header_version_rtx##m(); /* NV_TENSORRT_VERSION of the headers that copy was built with */      \
    std::unique_ptr<PixelFlowEngine> make_rtx_engine_rtx##m(const std::string& onnx, const std::string& plan_path, \
                                                            int w, int h, int scale);
TRT_RTX_EACH(TRT_RTX_DECLARE)
#undef TRT_RTX_DECLARE

// The header version a build's copy for this minor version was compiled with; 0: not compiled in.
inline int trt_rtx_header_version(int minor) {
#define TRT_RTX_CASE(m) \
    if (minor == m) return trt_rtx_header_version_rtx##m();
    TRT_RTX_EACH(TRT_RTX_CASE)
#undef TRT_RTX_CASE
    (void)minor;
    return 0;
}

// Builds or loads (plan_path) Pixel Flow on the TensorRT for RTX 1.<minor> that trt_loader loaded; nullptr: failed.
inline std::unique_ptr<PixelFlowEngine> make_rtx_engine(int minor, const std::string& onnx, const std::string& plan_path,
                                                        int w, int h, int scale) {
#define TRT_RTX_CASE(m) \
    if (minor == m) return make_rtx_engine_rtx##m(onnx, plan_path, w, h, scale);
    TRT_RTX_EACH(TRT_RTX_CASE)
#undef TRT_RTX_CASE
    (void)minor, (void)onnx, (void)plan_path, (void)w, (void)h, (void)scale;
    return nullptr;
}
