#pragma once
// Add-ons: what the player downloads on request instead of shipping (TensorRT, TensorRT for RTX, the Training
// add-on). Each is described as data: the files to download, pinned by URL, SHA-256 and size, and how each unpacks.
// One install builds the add-on in <dir>.new from files checked against their pins before anything is unpacked,
// then swaps it in (the old one kept until the new one is in place), so a failure or cancel leaves it as it was.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

enum class Unpack {
    Dlls,    // a wheel: <dll_folder>/*.dll and the licence, flattened into the add-on (entries refused by name are skipped)
    Python,  // python.org's embeddable zip -> python\ (must hold python.exe)
    Wheel,   // a Python wheel -> python\Lib\site-packages\ (any refused entry fails it)
    Ffmpeg,  // an FFmpeg release zip -> ffmpeg\ (ffmpeg.exe, ffprobe.exe and the licence only)
};

struct Pin {
    const char* url;
    const char* sha256;
    uint64_t size;
    Unpack unpack;
    const wchar_t* dll_folder = nullptr;  // Unpack::Dlls
};

struct Addon {
    const char* name;  // in messages: "TensorRT"
    std::string (*dir)();
    const char* removal_marker;  // in user_data_dir(): "Remove" while in use leaves it for the next start
    std::vector<Pin> pins;
    std::vector<std::string> hosts;     // every host a download may touch, redirects included
    std::vector<std::string> required;  // files the unpacked add-on must hold (a cut-off unpacking is refused)
    uint64_t unpacked_size;             // on disk, about
    // last step before the swap, in the staged folder (the Training add-on points its Python at the scripts)
    bool (*finish)(const std::filesystem::path& stage, std::string& error) = nullptr;
};

extern const Addon TENSORRT_ADDON;  // NVIDIA's TensorRT 11.5 runtime (pypi.nvidia.com, no login)
inline constexpr int TRT_RTX_ADDON_MINOR = 7;  // the TensorRT for RTX version its wheel carries (1.7)
extern const Addon TRT_RTX_ADDON;   // NVIDIA's public TensorRT for RTX runtime: Pixel Flow's engine without TensorRT

uint64_t download_size(const Addon& a);
std::string size_text(uint64_t bytes);  // as Windows' Explorer says it: "89 MB", "1.8 GB"

bool addon_installed(const Addon& a);  // every required file is there
// Download (progress: bytes so far of download_size), check, unpack, swap in. false + error on failure or cancel.
bool install_addon(const Addon& a, const std::function<void(uint64_t, uint64_t)>& progress,
                   const std::atomic<bool>& cancel, std::string& error);
// in_use (its files are loaded or running): marked for removal at the next start instead.
void remove_addon(const Addon& a, bool in_use);
void finish_pending_removal(const Addon& a);  // at start, before anything loads it
// One downloaded, verified file unpacked into the add-on being built (stage).
bool unpack_pin(const Pin& pin, const std::filesystem::path& file, const std::filesystem::path& stage, std::string& error);

int addon_selftest();  // part of --uitest; 0 on pass
