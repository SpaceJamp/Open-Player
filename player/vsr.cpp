#include "vsr.h"

#include <NvOnnxParser.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
using namespace nvinfer1;

static constexpr float SCENE_CUT = 0.12f;  // mean |pixel change| that counts as a cut (same as upscale.py)

static struct Logger : ILogger {
    void log(Severity s, const char* msg) noexcept override {
        if (s <= Severity::kWARNING) fprintf(stderr, "[tensorrt] %s\n", msg);
    }
} logger;

static std::vector<char> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

Vsr::~Vsr() {
    for (int i = 0; i < 2; i++) cudaFree(lr_[i]), cudaFree(hr_[i]);
    cudaFree(scratch_);
}

int Vsr::model_scale(const std::string& onnx) {
    // export.py writes the scale into the .ref header; the ONNX itself only has symbolic sizes
    int hdr[3] = {};
    std::ifstream(fs::path(onnx).replace_extension(".ref"), std::ios::binary).read((char*)hdr, sizeof hdr);
    return hdr[0];
}

namespace {
// Pixel Flow on the full TensorRT (linked, delay-loaded): its plan cached as <onnx>.<w>x<h>[.win].engine
class FullEngine final : public PixelFlowEngine {
public:
    bool open(const std::string& onnx, int w, int h, int s, bool allow_cache = true) {
        fs::path cache = engine_cache_name(onnx, w, h, Engine::Full, -1);
        std::error_code ec;
        bool cached = allow_cache && fs::exists(cache) && fs::last_write_time(cache, ec) >= fs::last_write_time(onnx, ec);
        std::vector<char> plan;
        if (cached) {
            plan = read_file(cache);
        } else {
            fprintf(stderr, "vsr: building TensorRT engine for %dx%d (first time only, can take a minute)\n", w, h);
            std::unique_ptr<IBuilder> b(createInferBuilder(logger));
            if (!b) return false;  // TensorRT logged why (usually a missing library)
            // strongly typed: the fp16 ONNX decides precision, no builder precision flags needed
#if NV_TENSORRT_MAJOR >= 11
            uint32_t flags = 0;  // strongly typed is the only mode in 11
#else
            uint32_t flags = 1U << (int)NetworkDefinitionCreationFlag::kSTRONGLY_TYPED;
#endif
            std::unique_ptr<INetworkDefinition> net(b->createNetworkV2(flags));
            std::unique_ptr<nvonnxparser::IParser> parser(nvonnxparser::createParser(*net, logger));
            if (!parser->parseFromFile(onnx.c_str(), (int)ILogger::Severity::kWARNING)) return false;
            std::unique_ptr<IBuilderConfig> cfg(b->createBuilderConfig());
            IOptimizationProfile* prof = b->createOptimizationProfile();
            auto fix = [&](const char* name, int H, int W) {
                for (auto k : {OptProfileSelector::kMIN, OptProfileSelector::kOPT, OptProfileSelector::kMAX})
                    prof->setDimensions(name, k, Dims4{1, 3, H, W});
            };
            fix("cur", h, w), fix("prev", h, w), fix("prev_hr", h * s, w * s);
            cfg->addOptimizationProfile(prof);
            std::unique_ptr<IHostMemory> m(b->buildSerializedNetwork(*net, *cfg));
            if (!m) return false;
            plan.assign((char*)m->data(), (char*)m->data() + m->size());
            std::ofstream(cache, std::ios::binary).write(plan.data(), plan.size());
        }
        runtime_.reset(createInferRuntime(logger));
        if (!runtime_) return false;
        engine_.reset(runtime_->deserializeCudaEngine(plan.data(), plan.size()));
        if (!engine_) {
            if (!cached) return false;
            fprintf(stderr, "vsr: cached engine is stale (TensorRT or driver changed), rebuilding\n");
            return open(onnx, w, h, s, false);
        }
        ctx_.reset(engine_->createExecutionContext());
        return ctx_ && ctx_->setInputShape("cur", Dims4{1, 3, h, w}) && ctx_->setInputShape("prev", Dims4{1, 3, h, w}) &&
               ctx_->setInputShape("prev_hr", Dims4{1, 3, h * s, w * s});
    }
    bool infer(const void* cur, const void* prev, const void* prev_hr, void* out, void* stream) override {
        ctx_->setTensorAddress("cur", const_cast<void*>(cur));
        ctx_->setTensorAddress("prev", const_cast<void*>(prev));
        ctx_->setTensorAddress("prev_hr", const_cast<void*>(prev_hr));
        ctx_->setTensorAddress("hr", out);
        return ctx_->enqueueV3((cudaStream_t)stream);
    }
    void save_cache() override {}  // a full TensorRT plan holds its kernels already

private:
    std::unique_ptr<IRuntime> runtime_;
    std::unique_ptr<ICudaEngine> engine_;
    std::unique_ptr<IExecutionContext> ctx_;
};
}  // namespace

bool Vsr::open(const std::string& onnx, int w, int h, cudaStream_t s, Engine engine, int rtx_minor) {
    w_ = w, h_ = h, s_ = s, scale_ = model_scale(onnx);
    if (scale_ <= 0) {
        fprintf(stderr, "vsr: missing %s (export.py writes it next to the .onnx)\n",
                fs::path(onnx).replace_extension(".ref").string().c_str());
        return false;
    }
    if (engine == Engine::Rtx) {
        engine_ = make_rtx_engine(rtx_minor, onnx, engine_cache_name(onnx, w, h, Engine::Rtx, rtx_minor), w, h, scale_);
    } else if (engine == Engine::Full) {
        auto full = std::make_unique<FullEngine>();
        if (full->open(onnx, w, h, scale_)) engine_ = std::move(full);
    }
    if (!engine_) return false;

    size_t n = 3ull * w * h, N = n * scale_ * scale_;
    for (int i = 0; i < 2; i++)
        if (cudaMalloc(&lr_[i], n * 2) || cudaMalloc(&hr_[i], N * 2)) return false;
    return cudaMalloc(&scratch_, sizeof(float)) == cudaSuccess;
}

void Vsr::save_cache() {
    if (engine_) engine_->save_cache();
}

const __half* Vsr::run(bool reset) {
    __half *cur = lr_[i_], *prev = lr_[i_ ^ 1], *prev_hr = hr_[i_ ^ 1], *out = hr_[i_];
    int n = 3 * w_ * h_;
    // no usable history (seek / VSR toggled / scene cut): start from this frame alone. The cut check runs on the
    // GPU; a CPU round trip here cost ~1.7 ms per frame, enough to miss 60 fps at 1080p -> 4K.
    if (!reset) abs_diff_sum(cur, prev, n, scratch_, s_);
    reset_state(cur, prev, prev_hr, w_, h_, scale_, reset ? nullptr : scratch_, SCENE_CUT * n, s_);
    engine_->infer(cur, prev, prev_hr, out, s_);
    i_ ^= 1;
    return out;
}

int Vsr::selftest(const std::string& onnx, Engine engine, int rtx_minor) {
    auto ref = read_file(fs::path(onnx).replace_extension(".ref"));
    if (ref.size() < 12) return fprintf(stderr, "selftest: no .ref next to %s\n", onnx.c_str()), 1;
    const int* hdr = (const int*)ref.data();
    int s = hdr[0], h = hdr[1], w = hdr[2];
    size_t n = 3ull * w * h, N = n * s * s;
    if (ref.size() != 12 + 4 * (2 * n + 3 * N))
        return fprintf(stderr, "selftest: .ref has the wrong size (made by an older export.py? export again)\n"), 1;
    const float* cur = (const float*)(ref.data() + 12);
    const float *prev = cur + n, *prev_hr = prev + n, *want = prev_hr + N, *up = want + N;

    cudaStream_t st;
    cudaStreamCreate(&st);
    Vsr v;
    if (!v.open(onnx, w, h, st, engine, rtx_minor)) return fprintf(stderr, "selftest: could not open engine\n"), 1;
    auto upload = [](__half* dst, const float* src, size_t count) {
        std::vector<__half> t(count);
        for (size_t i = 0; i < count; i++) t[i] = __float2half(src[i]);
        cudaMemcpy(dst, t.data(), count * 2, cudaMemcpyHostToDevice);
    };
    upload(v.lr_[0], cur, n), upload(v.lr_[1], prev, n), upload(v.hr_[1], prev_hr, N);
    v.engine_->infer(v.lr_[0], v.lr_[1], v.hr_[1], v.hr_[0], st);  // not run(): its scene-cut check would reset on random input
    std::vector<__half> got(N);
    cudaMemcpyAsync(got.data(), v.hr_[0], N * 2, cudaMemcpyDeviceToHost, st);
    if (cudaStreamSynchronize(st) != cudaSuccess) return fprintf(stderr, "selftest: CUDA error\n"), 1;

    double se = 0, worst = 0;
    for (size_t i = 0; i < N; i++) {
        double d = __half2float(got[i]) - want[i];
        se += d * d, worst = std::fmax(worst, std::fabs(d));
    }
    // scene-cut check: the random cur/prev pair differs by ~0.33 per value, a cut, so prev must become cur;
    // then the pair is identical, no cut, so prev_hr (zeroed) must stay untouched
    int ni = (int)n;
    abs_diff_sum(v.lr_[0], v.lr_[1], ni, v.scratch_, st);
    reset_state(v.lr_[0], v.lr_[1], v.hr_[1], w, h, s, v.scratch_, SCENE_CUT * ni, st);
    std::vector<__half> a(n), b(n);
    cudaMemcpyAsync(a.data(), v.lr_[0], n * 2, cudaMemcpyDeviceToHost, st);
    cudaMemcpyAsync(b.data(), v.lr_[1], n * 2, cudaMemcpyDeviceToHost, st);
    cudaMemsetAsync(v.hr_[1], 0, N * 2, st);
    abs_diff_sum(v.lr_[0], v.lr_[1], ni, v.scratch_, st);
    reset_state(v.lr_[0], v.lr_[1], v.hr_[1], w, h, s, v.scratch_, SCENE_CUT * ni, st);
    std::vector<__half> kept(N);
    cudaMemcpyAsync(kept.data(), v.hr_[1], N * 2, cudaMemcpyDeviceToHost, st);
    cudaStreamSynchronize(st);
    bool cut_ok = !memcmp(a.data(), b.data(), n * 2) &&
                  std::all_of(kept.begin(), kept.end(), [](__half x) { return __half2float(x) == 0; });
    if (!cut_ok) printf("selftest FAIL: scene-cut reset misbehaves\n");

    // a forced reset must start the shot exactly like training does: PyTorch's bilinear upscale of cur
    reset_state(v.lr_[0], v.lr_[1], v.hr_[1], w, h, s, nullptr, 0, st);
    cudaMemcpyAsync(kept.data(), v.hr_[1], N * 2, cudaMemcpyDeviceToHost, st);
    cudaStreamSynchronize(st);
    double up_err = 0;
    for (size_t i = 0; i < N; i++) up_err = std::fmax(up_err, std::fabs(__half2float(kept[i]) - up[i]));
    bool up_ok = up_err < 2e-3;  // fp16 rounding of values in [0,1] is under 5e-4; a half-pixel shift is ~1e-1
    if (!up_ok) printf("selftest FAIL: reset upscale differs from PyTorch by up to %.4f\n", up_err);

    // shrink kernel: bilinear sampling reproduces a linear gradient exactly, so shrinking f(x,y) = x + 2y from
    // w x h to 3/4 size must give f at each output pixel's centre mapped back (borders clamp, so interior only)
    int W = w * 3 / 4, H = h * 3 / 4;
    std::vector<__half> grad(3ull * w * h), small(3ull * W * H);
    for (int c = 0; c < 3; c++)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) grad[(size_t)c * w * h + y * w + x] = __float2half((x + 2 * y) / 256.f);
    cudaMemcpy(v.lr_[0], grad.data(), grad.size() * 2, cudaMemcpyHostToDevice);
    shrink_rgb(v.lr_[0], w, h, v.lr_[1], W, H, st);
    cudaMemcpyAsync(small.data(), v.lr_[1], small.size() * 2, cudaMemcpyDeviceToHost, st);
    cudaStreamSynchronize(st);
    double shrink_err = 0;
    for (int y = 2; y < H - 2; y++)
        for (int x = 2; x < W - 2; x++) {
            double u = (x + 0.5) * w / W - 0.5, vv = (y + 0.5) * h / H - 0.5;
            shrink_err = std::fmax(shrink_err, std::fabs(__half2float(small[y * W + x]) - (u + 2 * vv) / 256));
        }
    bool shrink_ok = shrink_err < 2e-3;  // fp16 rounding of values up to ~0.8
    if (!shrink_ok) printf("selftest FAIL: shrink kernel off by up to %.4f\n", shrink_err);

    double psnr = -10 * std::log10(se / N + 1e-12);
    // fp16 vs an fp32 reference on random-noise input: rounding alone lands around 43-47 dB (TensorRT 11.4 on
    // an RTX 5080: 43.7; PyTorch fp16: 46.3), while the same engine in fp32 matches to 81 dB. Wiring bugs land far lower.
    bool ok = psnr > 40 && cut_ok && up_ok && shrink_ok;
    printf("selftest %s: %.1f dB vs PyTorch, max error %.4f\n", ok ? "PASS" : "FAIL", psnr, worst);
    return ok ? 0 : 1;
}
