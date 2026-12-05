#include "addon.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

#include "check.h"
#include "paths.h"
#include "trt_loader.h"
#include "update.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;

const Addon TENSORRT_ADDON = {
    "TensorRT",
    addon_dir,
    "remove-tensorrt.txt",
    {{"https://pypi.nvidia.com/tensorrt-cu13-libs/tensorrt_cu13_libs-11.5.0.63-py3-none-win_amd64.whl",
      "d656f2e523e822993915ef8d7b70557afab69182f19315ddc8c326eacef2d645", 1958038086, Unpack::Dlls, L"tensorrt_libs"}},
    {"pypi.nvidia.com"},
    // everything Pixel Flow loads
    {"nvinfer_11.dll", "nvonnxparser_11.dll", "nvinfer_plugin_11.dll", "nvinfer_builder_resource_ptx_11.dll",
     "nvinfer_builder_resource_sm75_11.dll", "nvinfer_builder_resource_sm80_11.dll", "nvinfer_builder_resource_sm86_11.dll",
     "nvinfer_builder_resource_sm89_11.dll", "nvinfer_builder_resource_sm90_11.dll",
     "nvinfer_builder_resource_sm100_11.dll", "nvinfer_builder_resource_sm120_11.dll"},
    2300ull << 20,
};

const Addon TRT_RTX_ADDON = {
    "TensorRT for RTX",
    rtx_addon_dir,
    "remove-tensorrt-rtx.txt",
    {{"https://pypi.nvidia.com/tensorrt-rtx-cu13-libs/tensorrt_rtx_cu13_libs-1.7.1.116-py3-none-win_amd64.whl",
      "3f0bc38ffe0b755e9de672da7b9ed3c05ddfd2538160c36af2a1e0994508c940", 93129282, Unpack::Dlls, L"tensorrt_rtx_libs"}},
    {"pypi.nvidia.com"},
    {rtx_dll_name(TRT_RTX_ADDON_MINOR), rtx_parser_name(TRT_RTX_ADDON_MINOR)},
    300ull << 20,
};

uint64_t download_size(const Addon& a) {
    uint64_t n = 0;
    for (auto& p : a.pins) n += p.size;
    return n;
}

bool addon_installed(const Addon& a) {
    std::error_code ec;
    if (!fs::is_directory(fs::u8path(a.dir()), ec)) return false;
    for (auto& f : a.required)
        if (!fs::exists(fs::u8path(a.dir()) / fs::u8path(f), ec)) return false;
    return true;
}

#ifdef _WIN32
// Windows' own tar.exe (never one from PATH or the current folder); it refuses ".." and absolute entry names and
// then exits non-zero. Its exit code; -1: it couldn't run.
static int tar_extract(const fs::path& zip, const fs::path& into, const std::vector<std::wstring>& patterns) {
    wchar_t sys[MAX_PATH];
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return -1;
    std::wstring exe = std::wstring(sys) + L"\\tar.exe";
    // it reads its arguments in the system code page: a user name outside it (a Cyrillic one on an English Windows) would not survive.
    // So it runs in the folder to unpack into and gets names relative to it, which are ours and ASCII.
    std::error_code ec;
    const fs::path rel = fs::relative(zip, into, ec);
    std::wstring cmd = L"\"" + exe + L"\" -xf \"" + (ec || rel.empty() ? zip : rel).wstring() + L"\" -C .";
    for (auto& p : patterns) cmd += L" \"" + p + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        into.wstring().c_str(), &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return (int)code;
}
#else
static int tar_extract(const fs::path&, const fs::path&, const std::vector<std::wstring>&) { return -1; }
#endif

bool unpack_pin(const Pin& pin, const fs::path& file, const fs::path& stage, std::string& error) {
    std::error_code ec;
    const std::string name = file.filename().u8string();
    // whole packages: any error (a refused entry, a full disk) fails the file, a half package would only fail later
    auto tar_all = [&](const fs::path& dest, const std::vector<std::wstring>& patterns) {
        fs::create_directories(dest, ec);
        return !ec && tar_extract(file, dest, patterns) == 0 ? true : (error = "couldn't unpack " + name, false);
    };
    // picked files: only the matches are kept, flattened into dest
    auto pick = [&](const fs::path& dest, const std::vector<std::wstring>& patterns, const char* ext) {
        const fs::path raw = stage / "raw";
        fs::remove_all(raw, ec);
        fs::create_directories(raw, ec), fs::create_directories(dest, ec);
        const int code = tar_extract(file, raw, patterns);
        int n = 0;
        for (auto& e : fs::recursive_directory_iterator(raw, ec))
            if (e.is_regular_file(ec) && (!ext || e.path().extension() == ext || e.path().filename() == "LICENSE" ||
                                          e.path().filename() == "LICENSE.txt"))
                fs::rename(e.path(), dest / e.path().filename(), ec), n += !ec;
        fs::remove_all(raw, ec);
        return code < 0 ? (error = "couldn't run Windows' tar.exe", -1) : n;
    };
    switch (pin.unpack) {
    case Unpack::Dlls:
        // its exit code doesn't decide: entries refused by name make it non-zero; the required files do
        return pick(stage, {std::wstring(pin.dll_folder) + L"/*.dll", L"*.dist-info/LICENSE.txt"}, ".dll") >= 0;
    case Unpack::Python:
        return tar_all(stage / "python", {}) &&
               (fs::exists(stage / "python" / "python.exe", ec) ? true : (error = "no python.exe in the download", false));
    case Unpack::Wheel: return tar_all(stage / "python" / "Lib" / "site-packages", {});
    case Unpack::Ffmpeg:
        if (pick(stage / "ffmpeg", {L"*/bin/ffmpeg.exe", L"*/bin/ffprobe.exe", L"*/LICENSE"}, nullptr) < 0) return false;
        return fs::exists(stage / "ffmpeg" / "ffmpeg.exe", ec) && fs::exists(stage / "ffmpeg" / "ffprobe.exe", ec)
                   ? true
                   : (error = "no ffmpeg.exe/ffprobe.exe in the download", false);
    }
    return false;
}

std::string size_text(uint64_t bytes) {
    char b[32];
    if (bytes < (1ull << 30)) snprintf(b, sizeof b, "%.0f MB", bytes / 1048576.0);
    else snprintf(b, sizeof b, "%.1f GB", bytes / 1073741824.0);
    return b;
}

bool install_addon(const Addon& a, const std::function<void(uint64_t, uint64_t)>& progress,
                   const std::atomic<bool>& cancel, std::string& error) {
#ifdef _WIN32
    const fs::path base = fs::u8path(user_data_dir()), dir = fs::u8path(a.dir()), dl = fs::u8path(a.dir() + ".download");
    fs::path stage = dir, old = dir;
    stage += ".new", old += ".old";
    std::error_code ec;
    auto fail = [&](const std::string& why) {
        fs::remove_all(stage, ec), fs::remove_all(dl, ec);
        return error = why, false;
    };
    fs::create_directories(base, ec);
    // the unpacked add-on and the largest download are both on disk for a moment
    uint64_t largest = 0;
    for (auto& p : a.pins) largest = std::max(largest, p.size);
    const uint64_t need = (a.unpacked_size + largest) / 10 * 11;
    if (fs::space(base, ec).available < need && !ec) return error = "needs " + size_text(need) + " of free disk space", false;
    fs::remove_all(stage, ec), fs::remove_all(dl, ec);
    if (!fs::create_directories(stage, ec) || !fs::create_directories(dl, ec)) return fail("can't create " + stage.u8string());
    const uint64_t total = download_size(a);
    uint64_t done = 0;
    for (size_t i = 0; i < a.pins.size(); i++) {
        const Pin& pin = a.pins[i];
        const fs::path file = dl / ("file-" + std::to_string(i));
        if (!https_download(pin.url, file.u8string(), pin.size, a.hosts,
                            [&](uint64_t got, uint64_t) { if (progress) progress(done + got, total); }, cancel, error))
            return fail(error);
        if (cancel) return fail("cancelled");  // the hash and the unpacking take a while too
        if (!verify_file_sha256(file.u8string(), pin.sha256))
            return fail(std::string("a download doesn't match its published file: ") + pin.url);
        if (!unpack_pin(pin, file, stage, error)) return fail(error);
        fs::remove(file, ec);
        done += pin.size;
        if (cancel) return fail("cancelled");
    }
    for (auto& f : a.required)
        if (!fs::exists(stage / fs::u8path(f), ec)) return fail("the add-on is incomplete (no " + f + ")");
    if (a.finish && !a.finish(stage, error)) return fail(error);
    fs::remove_all(dl, ec);
    // the old add-on aside in one step (refused whole while it's in use, never half deleted), the new one in
    fs::remove_all(old, ec);
    const bool had = fs::exists(dir, ec);
    if (had) fs::rename(dir, old, ec);
    if (had && ec) return fail(std::string("close and reopen the player first: the current ") + a.name + " is in use");
    fs::rename(stage, dir, ec);
    if (ec) {
        if (had) fs::rename(old, dir, ec);
        return fail("can't move the add-on into place");
    }
    fs::remove_all(old, ec);
    fs::remove(base / a.removal_marker, ec);  // a removal still waiting for the next start must not take this one
    return true;
#else
    (void)a, (void)progress, (void)cancel;
    return error = "add-ons are Windows-only", false;
#endif
}

// Moves the add-on aside in one step, then deletes it: a rename is refused whole while anything inside is open (in
// this player or another one), where deleting would take every file that isn't and leave a half add-on.
static bool delete_whole(const Addon& a) {
    std::error_code ec;
    const fs::path dir = fs::u8path(a.dir()), gone = fs::u8path(a.dir() + ".del");
    fs::remove_all(gone, ec);  // one left by an earlier delete that couldn't finish
    if (fs::exists(dir, ec)) fs::rename(dir, gone, ec);
    if (ec) return false;
    fs::remove_all(gone, ec);
    return true;
}

void remove_addon(const Addon& a, bool in_use) {
    if (in_use || !delete_whole(a)) std::ofstream(fs::u8path(user_data_dir()) / a.removal_marker) << "remove at next start\n";
}

void finish_pending_removal(const Addon& a) {
    std::error_code ec;
    const fs::path marker = fs::u8path(user_data_dir()) / a.removal_marker;
    if (!fs::exists(marker, ec)) return;
    for (int i = 0; i < 30; i++) {  // a reopen starts this process before the old one has let go of the files
        if (delete_whole(a)) return (void)fs::remove(marker, ec);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// --- tests ---
static uint32_t crc32(const std::string& s) {
    uint32_t c = 0xffffffff;
    for (unsigned char b : s) {
        c ^= b;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320 & (0 - (c & 1)));
    }
    return ~c;
}
// a stored (uncompressed) zip with any entry names, hostile ones included
static void write_zip(const fs::path& to, const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string out, cd;
    auto u16 = [](std::string& s, uint16_t v) { s.append((const char*)&v, 2); };
    auto u32 = [](std::string& s, uint32_t v) { s.append((const char*)&v, 4); };
    for (auto& [name, data] : entries) {
        uint32_t off = (uint32_t)out.size(), crc = crc32(data), n = (uint32_t)data.size();
        u32(out, 0x04034b50), u16(out, 20), u16(out, 0), u16(out, 0), u16(out, 0), u16(out, 0);
        u32(out, crc), u32(out, n), u32(out, n), u16(out, (uint16_t)name.size()), u16(out, 0);
        out += name + data;
        u32(cd, 0x02014b50), u16(cd, 20), u16(cd, 20), u16(cd, 0), u16(cd, 0), u16(cd, 0), u16(cd, 0);
        u32(cd, crc), u32(cd, n), u32(cd, n), u16(cd, (uint16_t)name.size()), u16(cd, 0), u16(cd, 0), u16(cd, 0);
        u16(cd, 0), u32(cd, 0), u32(cd, off);
        cd += name;
    }
    std::string end;
    u32(end, 0x06054b50), u16(end, 0), u16(end, 0), u16(end, (uint16_t)entries.size()), u16(end, (uint16_t)entries.size());
    u32(end, (uint32_t)cd.size()), u32(end, (uint32_t)out.size()), u16(end, 0);
    std::ofstream(to, std::ios::binary) << out << cd << end;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

int addon_selftest() {
    int fails = 0;
    check(size_text(TRT_RTX_ADDON.pins[0].size) == "89 MB" && size_text(TENSORRT_ADDON.pins[0].size) == "1.8 GB" &&
          size_text(1ull << 30) == "1.0 GB" && size_text(0) == "0 MB");
    for (const Addon* a : {&TENSORRT_ADDON, &TRT_RTX_ADDON})
        for (auto& p : a->pins) check(std::string(p.url).rfind("https://pypi.nvidia.com/", 0) == 0 && std::string(p.sha256).size() == 64);
#ifdef _WIN32
    // the build can load the TensorRT for RTX its add-on downloads
    check(std::count(rtx_minors().begin(), rtx_minors().end(), TRT_RTX_ADDON_MINOR) == 1);
    // a non-ASCII folder, as a user profile like C:\Users\Zoë would give
    const fs::path base = fs::temp_directory_path() / fs::u8path("op-zo\xc3\xab-addon-test"), stage = base / "x.new";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(stage);
    std::string err;
    const Pin dlls{"", "", 1, Unpack::Dlls, L"tensorrt_libs"}, wheel{"", "", 1, Unpack::Wheel},
        python{"", "", 1, Unpack::Python}, ffmpeg{"", "", 1, Unpack::Ffmpeg};

    // a DLL wheel: its DLLs and licence, flattened; other folders and ".." entries land nowhere
    write_zip(base / "t.whl", {{"tensorrt_libs/a.dll", "A"}, {"tensorrt_libs/../evil.dll", "E"}, {"other/b.dll", "B"},
                               {"tensorrt_libs/__init__.py", "x"}, {"tensorrt_cu13_libs-11.5.0.63.dist-info/LICENSE.txt", "L"}});
    check(unpack_pin(dlls, base / "t.whl", stage, err));
    check(slurp(stage / "a.dll") == "A" && fs::exists(stage / "LICENSE.txt") && !fs::exists(stage / "b.dll"));
    check(!fs::exists(stage / "__init__.py") && !fs::exists(base / "evil.dll") && !fs::exists(stage / "evil.dll"));
    check(!fs::exists(stage / "raw"));

    // a wheel unpacks with its folders into python\Lib\site-packages; one with a ".." entry is refused whole
    write_zip(base / "w.whl", {{"pkg/__init__.py", "A"}, {"pkg/sub/m.py", "B"}});
    check(unpack_pin(wheel, base / "w.whl", stage, err));
    const fs::path sp = stage / "python" / "Lib" / "site-packages";
    check(slurp(sp / "pkg" / "__init__.py") == "A" && slurp(sp / "pkg" / "sub" / "m.py") == "B");
    write_zip(base / "evil.whl", {{"pkg/ok.py", "A"}, {"pkg/../../../evil.py", "E"}});
    check(!unpack_pin(wheel, base / "evil.whl", base / "e2", err));
    check(!fs::exists(base / "evil.py") && !fs::exists(base / "e2" / "evil.py"));

    // the embeddable Python unpacks into python\ and must hold python.exe
    write_zip(base / "p.zip", {{"python.exe", "X"}, {"python313._pth", "python313.zip\n"}});
    check(unpack_pin(python, base / "p.zip", stage, err) && slurp(stage / "python" / "python.exe") == "X");
    write_zip(base / "p2.zip", {{"python313._pth", "x"}});
    check(!unpack_pin(python, base / "p2.zip", base / "p2", err));

    // FFmpeg's zip: only ffmpeg.exe, ffprobe.exe and the licence, flattened into ffmpeg\; without them refused
    write_zip(base / "f.zip", {{"ffmpeg-9.1/bin/ffmpeg.exe", "F"}, {"ffmpeg-9.1/bin/ffprobe.exe", "P"},
                               {"ffmpeg-9.1/bin/ffplay.exe", "Y"}, {"ffmpeg-9.1/LICENSE", "L"}, {"ffmpeg-9.1/doc/x.html", "D"}});
    check(unpack_pin(ffmpeg, base / "f.zip", stage, err));
    check(slurp(stage / "ffmpeg" / "ffmpeg.exe") == "F" && slurp(stage / "ffmpeg" / "ffprobe.exe") == "P");
    check(fs::exists(stage / "ffmpeg" / "LICENSE") && !fs::exists(stage / "ffmpeg" / "ffplay.exe") &&
          !fs::exists(stage / "ffmpeg" / "x.html"));
    write_zip(base / "bad.zip", {{"ffmpeg-9.1/LICENSE", "L"}});
    check(!unpack_pin(ffmpeg, base / "bad.zip", base / "b2", err));

    // installed: every required file there. A cancelled install leaves no .new or download, the add-on as it was
    const fs::path rd = fs::u8path(TRT_RTX_ADDON.dir());
    fs::remove_all(rd, ec);
    check(!addon_installed(TRT_RTX_ADDON));
    fs::create_directories(rd);
    for (auto& f : TRT_RTX_ADDON.required) std::ofstream(rd / f) << "x";
    check(addon_installed(TRT_RTX_ADDON));
    std::atomic<bool> cancel{true};
    check(!install_addon(TRT_RTX_ADDON, nullptr, cancel, err));
    check(addon_installed(TRT_RTX_ADDON) && !fs::exists(rd.u8string() + ".new") && !fs::exists(rd.u8string() + ".download"));

    // Remove while in use marks it, and the next start finishes the job; not in use, it goes at once
    remove_addon(TRT_RTX_ADDON, true);
    check(addon_installed(TRT_RTX_ADDON));
    finish_pending_removal(TRT_RTX_ADDON);
    check(!fs::exists(rd) && !fs::exists(fs::u8path(user_data_dir()) / TRT_RTX_ADDON.removal_marker));
    fs::create_directories(rd);
    remove_addon(TRT_RTX_ADDON, false);
    check(!fs::exists(rd));
    // a file open inside (another player using it): nothing is deleted, the removal waits for the next start
    fs::create_directories(rd);
    for (auto& f : TRT_RTX_ADDON.required) std::ofstream(rd / f) << "x";
    HANDLE open = CreateFileW((rd / TRT_RTX_ADDON.required[0]).wstring().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    remove_addon(TRT_RTX_ADDON, false);
    check(addon_installed(TRT_RTX_ADDON) && fs::exists(fs::u8path(user_data_dir()) / TRT_RTX_ADDON.removal_marker));
    CloseHandle(open);
    finish_pending_removal(TRT_RTX_ADDON);
    check(!fs::exists(rd) && !fs::exists(rd.u8string() + ".del"));
    fs::remove_all(base, ec);
#endif
    return fails ? 1 : 0;
}
