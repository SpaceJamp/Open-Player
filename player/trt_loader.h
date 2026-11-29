#pragma once
// Finding TensorRT at run time. On Windows the player starts without it (its DLLs are delay-loaded) and loads it
// only from known folders: the user's own TensorRT 11.x folder (Settings), the add-on folder, or next to the
// program (developer builds). Plus the version lines shown in Settings > About, the log and --check.
#include <string>
#include <vector>

enum class TrtFrom { None, UserFolder, AddOn, NextToExe };

// Loads TensorRT 11 from the first folder that has it: user_folder, the add-on, next to the program. version: "11.5.0"; why_not: the reason when None.
TrtFrom load_tensorrt(const std::string& user_folder, std::string& version, std::string& why_not);

// Pixel Flow's engine: the full TensorRT (faster) when it loaded, else TensorRT for RTX, else none.
enum class Engine { None, Full, Rtx };
Engine choose_engine(bool full_ok, bool rtx_ok);
std::string rtx_dll_name(int minor);     // "tensorrt_rtx_1_<minor>.dll"
std::string rtx_parser_name(int minor);  // "tensorrt_onnxparser_rtx_1_<minor>.dll"
// TensorRT for RTX: the newest version this build supports (rtx_minors()) found in user_folder, the add-on or next to
// the program, loaded. minor: its minor version (-1: none).
bool load_trt_rtx(const std::string& user_folder, std::string& version, int& minor, std::string& why_not);
const std::vector<int>& rtx_minors();  // the TensorRT for RTX versions compiled in, newest first (1.8 -> 8)
void* rtx_module();         // the loaded TensorRT for RTX DLL (HMODULE), for its entry points; nullptr: none
void* rtx_parser_module();  // its ONNX parser DLL
// Where a built engine for this model and input size is cached: <onnx>.<w>x<h>[.win].engine (full TensorRT, as
// before) or <onnx>.<w>x<h>.rtx<minor>.engine (TensorRT for RTX 1.<minor>).
std::string engine_cache_name(const std::string& onnx, int w, int h, Engine e, int rtx_minor);
bool rtx_from_addon();  // the loaded TensorRT for RTX is the add-on's (not your folder's)

// "NVIDIA RTX VSR: <nvngx_vsr.dll version> (SDK API 1.5.0)"; ", not in use" when not opened; why not when it failed
std::string rtx_vsr_line(bool tried, bool available);
std::string driver_line();       // "NVIDIA driver: CUDA 13.5"
// What Pixel Flow runs on, and why: the full TensorRT (faster) when it loads, else TensorRT for RTX (loaded only
// then: its DLL is big), else none. force (--engine, developers): "full" or "rtx" tries only that one.
struct EngineProbe {
    TrtFrom trt_from = TrtFrom::None;
    std::string trt_version, trt_why;
    int rtx_minor = -1;
    std::string rtx_version, rtx_why = "not needed: the full TensorRT is there";
    Engine engine = Engine::None;
    std::string trt_desc() const;     // "11.5.0 (add-on)" / "not installed (Pixel Flow needs the TensorRT add-on)"
    std::string trt_line() const { return "TensorRT: " + trt_desc(); }
    std::string engine_line() const;  // "Pixel Flow engine: TensorRT 11.5.0 (add-on)" / "... TensorRT for RTX 1.7.1" / "... none (...)"
};
EngineProbe probe_engine(const std::string& trt_folder, const std::string& rtx_folder, const std::string& force);
// What a folder picked in Settings holds (also in its bin\, as NVIDIA's zips unpack): the full TensorRT 11, or a
// TensorRT for RTX this build has. dir: the folder its DLLs are in.
enum class FolderKind { None, Full, Rtx };
FolderKind classify_trt_folder(const std::string& picked, std::string& dir);
int trt_loader_selftest();       // part of --uitest; 0 on pass
