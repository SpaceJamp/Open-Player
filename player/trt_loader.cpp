#include "trt_loader.h"
#include "paths.h"
#include "check.h"
#include "rtx_backend.h"

#include <cuda.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>


#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#ifdef HAVE_RTX_VSR
#include "nvsdk_ngx_defs.h"
#endif
#else
#include <NvInfer.h>
#endif

namespace fs = std::filesystem;
static constexpr const char* TRT_DLL = "nvinfer_11.dll";

std::string EngineProbe::trt_desc() const {
    if (trt_from == TrtFrom::None)
        return (trt_why.empty() ? std::string("not installed") : trt_why) + " (Pixel Flow needs the TensorRT add-on)";
    const char* where = trt_from == TrtFrom::AddOn ? "add-on" : trt_from == TrtFrom::UserFolder ? "your folder"
                                                                                               : "next to the program";
    return trt_version + " (" + where + ")";
}

std::string EngineProbe::engine_line() const {
    if (engine == Engine::Full) return "Pixel Flow engine: TensorRT " + trt_desc();
    if (engine == Engine::Rtx) return "Pixel Flow engine: TensorRT for RTX " + rtx_version;
    return "Pixel Flow engine: none (download TensorRT for RTX in Settings > Upscaling)";
}

EngineProbe probe_engine(const std::string& trt_folder, const std::string& rtx_folder, const std::string& force) {
    EngineProbe p;
    const bool force_rtx = force == "rtx", force_full = force == "full";
    if (!force_rtx) p.trt_from = load_tensorrt(trt_folder, p.trt_version, p.trt_why);
    const bool rtx_ok = p.trt_from == TrtFrom::None && !force_full &&
                        load_trt_rtx(rtx_folder, p.rtx_version, p.rtx_minor, p.rtx_why);
    p.engine = choose_engine(p.trt_from != TrtFrom::None, rtx_ok);
    return p;
}

static std::string dotted(int v) {  // major*10000 + minor*100 + patch
    return std::to_string(v / 10000) + "." + std::to_string(v / 100 % 100) + "." + std::to_string(v % 100);
}

TrtFrom load_tensorrt(const std::string& user_folder, std::string& version, std::string& why_not) {
#ifdef _WIN32
    const TrtFrom kinds[] = {TrtFrom::UserFolder, TrtFrom::AddOn, TrtFrom::NextToExe};
    const std::string dirs[] = {user_folder, addon_dir(), program_dir()};
    why_not = "not installed";
    for (int i = 0; i < 3; i++) {
        if (dirs[i].empty()) continue;
        fs::path d = fs::u8path(dirs[i]);
        std::error_code ec;
        if (!fs::exists(d / TRT_DLL, ec)) {
            if (i == 0) why_not = "not found in " + dirs[i];
            continue;
        }
        // nvinfer loads its builder DLLs by name: from this folder, not the current one or PATH
        SetDllDirectoryW(d.wstring().c_str());
        HMODULE inf = LoadLibraryExW((d / TRT_DLL).wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        HMODULE onnx = inf ? LoadLibraryExW((d / "nvonnxparser_11.dll").wstring().c_str(), nullptr,
                                            LOAD_WITH_ALTERED_SEARCH_PATH)
                           : nullptr;
        auto ver = inf ? (int32_t(*)())GetProcAddress(inf, "getInferLibVersion") : nullptr;
        int v = ver ? ver() : 0;
        if (!inf || !onnx || !ver || v / 10000 != 11) {
            why_not = v && v / 10000 != 11 ? "TensorRT " + dotted(v) + " in " + dirs[i] + " (needs 11.x)"
                                            : "can't load TensorRT from " + dirs[i];
            // unloaded again, so a broken add-on can be replaced and the next folder's DLLs can load
            if (onnx) FreeLibrary(onnx);
            if (inf) FreeLibrary(inf);
            SetDllDirectoryW(L"");  // back to: never the current folder
            continue;
        }
        version = dotted(v);
        return kinds[i];
    }
    return TrtFrom::None;
#else
    (void)user_folder, (void)why_not;
    version = dotted(getInferLibVersion());  // linked as usual on Linux
    return TrtFrom::NextToExe;
#endif
}

std::string rtx_vsr_line(bool tried, bool available) {
#if defined(_WIN32) && defined(HAVE_RTX_VSR)
    std::string api = std::to_string((NVSDK_NGX_VERSION_API_MACRO >> 4) & 0xf) + "." +
                      std::to_string(NVSDK_NGX_VERSION_API_MACRO & 0xf) + ".0";
    if (tried && !available) return "NVIDIA RTX VSR: not available on this GPU or driver (SDK API " + api + ")";
    // the version Windows shows in the file's Properties > Details: nothing inside the DLL is inspected
    wchar_t path[MAX_PATH * 4];
    HMODULE m = GetModuleHandleW(L"nvngx_vsr.dll");
    DWORD n = m ? GetModuleFileNameW(m, path, (DWORD)std::size(path)) : 0;
    std::wstring file = n ? std::wstring(path, n) : (fs::u8path(program_dir()) / "nvngx_vsr.dll").wstring();
    std::string ver = "unknown version";
    DWORD dummy = 0, size = GetFileVersionInfoSizeW(file.c_str(), &dummy);
    std::vector<char> buf(size);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (size && GetFileVersionInfoW(file.c_str(), 0, size, buf.data()) &&
        VerQueryValueW(buf.data(), L"\\", (void**)&fi, &len) && fi)
        ver = std::to_string(HIWORD(fi->dwFileVersionMS)) + "." + std::to_string(LOWORD(fi->dwFileVersionMS)) + "." +
              std::to_string(HIWORD(fi->dwFileVersionLS)) + "." + std::to_string(LOWORD(fi->dwFileVersionLS));
    return "NVIDIA RTX VSR: " + ver + " (SDK API " + api + ")" + (tried ? "" : ", not in use");
#else
    (void)tried, (void)available;
    return "NVIDIA RTX VSR: not in this build";
#endif
}

std::string driver_line() {
    int v = 0;
    if (cuDriverGetVersion(&v) != CUDA_SUCCESS || !v) return "NVIDIA driver: not found";
    return "NVIDIA driver: CUDA " + std::to_string(v / 1000) + "." + std::to_string(v % 1000 / 10);
}

Engine choose_engine(bool full_ok, bool rtx_ok) { return full_ok ? Engine::Full : rtx_ok ? Engine::Rtx : Engine::None; }
std::string rtx_dll_name(int minor) { return "tensorrt_rtx_1_" + std::to_string(minor) + ".dll"; }
std::string rtx_parser_name(int minor) { return "tensorrt_onnxparser_rtx_1_" + std::to_string(minor) + ".dll"; }

const std::vector<int>& rtx_minors() {
#define TRT_RTX_ITEM(m) m,
    static const std::vector<int> v = {TRT_RTX_EACH(TRT_RTX_ITEM)};
#undef TRT_RTX_ITEM
    return v;
}

#ifdef _WIN32
static HMODULE g_rtx = nullptr, g_rtx_parser = nullptr;  // kept loaded: the engine code takes its entry points
#endif
void* rtx_module() {
#ifdef _WIN32
    return g_rtx;
#else
    return nullptr;
#endif
}
void* rtx_parser_module() {
#ifdef _WIN32
    return g_rtx_parser;
#else
    return nullptr;
#endif
}

bool load_trt_rtx(const std::string& user_folder, std::string& version, int& minor, std::string& why_not) {
    minor = -1;
    why_not = rtx_minors().empty() ? "this build has no TensorRT for RTX" : "not installed";
#ifdef _WIN32
    for (int m : rtx_minors())  // newest first: a 1.8 you chose wins over the 1.7 add-on
        for (const std::string& dir : {user_folder, rtx_addon_dir(), program_dir()}) {
            if (dir.empty()) continue;
            const fs::path d = fs::u8path(dir);
            std::error_code ec;
            if (!fs::exists(d / rtx_dll_name(m), ec)) continue;
            wchar_t old_dir[MAX_PATH * 2] = L"";  // the full TensorRT's folder, if load_tensorrt set it (--engine rtx)
            GetDllDirectoryW(MAX_PATH * 2, old_dir);
            SetDllDirectoryW(d.wstring().c_str());
            HMODULE lib = LoadLibraryExW((d / rtx_dll_name(m)).wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            HMODULE parser = lib ? LoadLibraryExW((d / rtx_parser_name(m)).wstring().c_str(), nullptr,
                                                  LOAD_WITH_ALTERED_SEARCH_PATH)
                                 : nullptr;
            SetDllDirectoryW(old_dir);  // empty: never the current folder
            auto ver = lib ? (int32_t(*)())GetProcAddress(lib, "getInferLibVersion") : nullptr;
            const int v = ver ? ver() : 0;
            if (!lib || !parser || !ver || v / 10000 != 1 || v / 100 % 100 != m) {  // the DLL must be what its name says
                why_not = "can't load TensorRT for RTX from " + dir;
                if (parser) FreeLibrary(parser);
                if (lib) FreeLibrary(lib);
                continue;
            }
            g_rtx = lib, g_rtx_parser = parser, version = dotted(v), minor = m;
            return true;
        }
#else
    (void)user_folder, (void)version;
#endif
    return false;
}

bool rtx_from_addon() {
#ifdef _WIN32
    wchar_t p[MAX_PATH * 2];
    if (!g_rtx || !GetModuleFileNameW(g_rtx, p, MAX_PATH * 2)) return false;
    std::error_code ec;
    return fs::equivalent(fs::path(p).parent_path(), fs::u8path(rtx_addon_dir()), ec);
#else
    return false;
#endif
}

std::string engine_cache_name(const std::string& onnx, int w, int h, Engine e, int rtx_minor) {
    const std::string base = onnx + "." + std::to_string(w) + "x" + std::to_string(h);
    if (e == Engine::Rtx) return base + ".rtx" + std::to_string(rtx_minor) + ".engine";
#ifdef _WIN32  // plans only load on the platform that built them; WSL and Windows share the model's folder
    return base + ".win.engine";
#else
    return base + ".engine";
#endif
}


FolderKind classify_trt_folder(const std::string& picked, std::string& dir) {
    std::error_code ec;
    const fs::path p = fs::u8path(picked);
    for (const fs::path& d : {p, p / "bin"})
        if (fs::exists(d / TRT_DLL, ec)) return dir = d.u8string(), FolderKind::Full;
    for (int m : rtx_minors())
        for (const fs::path& d : {p, p / "bin"})
            if (fs::exists(d / rtx_dll_name(m), ec) && fs::exists(d / rtx_parser_name(m), ec))
                return dir = d.u8string(), FolderKind::Rtx;
    return FolderKind::None;
}

int trt_loader_selftest() {
    int fails = 0;

    EngineProbe p;
    p.trt_from = TrtFrom::AddOn, p.trt_version = "11.5.0", p.engine = Engine::Full;
    check(p.trt_line() == "TensorRT: 11.5.0 (add-on)" && p.engine_line() == "Pixel Flow engine: TensorRT 11.5.0 (add-on)");
    p.trt_from = TrtFrom::UserFolder, p.trt_version = "11.7.1";
    check(p.trt_line() == "TensorRT: 11.7.1 (your folder)");
    p = {};
    p.trt_why = "not installed", p.engine = Engine::Rtx, p.rtx_version = "1.7.1";
    check(p.trt_line() == "TensorRT: not installed (Pixel Flow needs the TensorRT add-on)" &&
          p.engine_line() == "Pixel Flow engine: TensorRT for RTX 1.7.1");
    p.engine = Engine::None;
    check(p.engine_line() == "Pixel Flow engine: none (download TensorRT for RTX in Settings > Upscaling)");

    // the engine: the full TensorRT when it's there (faster), else TensorRT for RTX
    check(choose_engine(true, true) == Engine::Full && choose_engine(false, true) == Engine::Rtx);
    check(choose_engine(true, false) == Engine::Full && choose_engine(false, false) == Engine::None);
    check(rtx_dll_name(8) == "tensorrt_rtx_1_8.dll" && rtx_parser_name(7) == "tensorrt_onnxparser_rtx_1_7.dll");
    // an engine plan is only ever read by the engine (and version) that built it
    const std::string full = engine_cache_name("D:/m/vsr.onnx", 1920, 1080, Engine::Full, -1),
                      r7 = engine_cache_name("D:/m/vsr.onnx", 1920, 1080, Engine::Rtx, 7),
                      r8 = engine_cache_name("D:/m/vsr.onnx", 1920, 1080, Engine::Rtx, 8);
#ifdef _WIN32
    check(full == "D:/m/vsr.onnx.1920x1080.win.engine");  // today's name: existing caches stay valid
#endif
    check(r7 == "D:/m/vsr.onnx.1920x1080.rtx7.engine" && r8 != r7 && r7 != full);
    // each compiled-in TensorRT for RTX copy was built with its own version's headers (1.<minor>.x)
    for (int m : rtx_minors()) check(trt_rtx_header_version(m) / 10000 == 1 && trt_rtx_header_version(m) / 100 % 100 == m);
#ifdef _WIN32
    check(rtx_minors().size() >= 1);  // the build machine has an SDK: the release must carry TensorRT for RTX
#endif
    {  // a picked folder: the full TensorRT (in it or its bin\) goes first; TensorRT for RTX needs its parser too
        const fs::path f = fs::temp_directory_path() / "op-classify";
        std::error_code ec;
        fs::remove_all(f, ec);
        fs::create_directories(f / "full" / "bin"), fs::create_directories(f / "rtx"), fs::create_directories(f / "half");
        std::ofstream(f / "full" / "bin" / TRT_DLL) << "x";
        std::string dir;
        check(classify_trt_folder((f / "full").u8string(), dir) == FolderKind::Full && fs::path(dir) == f / "full" / "bin");
        if (!rtx_minors().empty()) {
            const int m = rtx_minors()[0];
            std::ofstream(f / "rtx" / rtx_dll_name(m)) << "x", std::ofstream(f / "rtx" / rtx_parser_name(m)) << "x";
            std::ofstream(f / "half" / rtx_dll_name(m)) << "x";
            check(classify_trt_folder((f / "rtx").u8string(), dir) == FolderKind::Rtx && fs::path(dir) == f / "rtx");
        }
        check(classify_trt_folder((f / "half").u8string(), dir) == FolderKind::None);
        fs::remove_all(f, ec);
    }
    {  // nothing installed (a temp data folder): not loaded, and says why
        ScopedEnv data_home("XDG_DATA_HOME", (fs::temp_directory_path() / "op-rtx-none").string());
        std::string ver, why;
        int minor = -1;
        check(!load_trt_rtx("", ver, minor, why) && !why.empty() && minor == -1);
    }
    return fails ? 1 : 0;
}
