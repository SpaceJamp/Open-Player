#include "paths.h"
#include "check.h"

#include <cstdlib>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#endif

namespace fs = std::filesystem;

std::string config_dir() {
    const char* xdg = getenv("XDG_CONFIG_HOME");
#ifdef _WIN32
    const char* appdata = getenv("APPDATA");
    fs::path base = xdg && *xdg ? fs::path(xdg) : appdata && *appdata ? fs::path(appdata) : fs::path(".");
#else
    const char* home = getenv("HOME");
    fs::path base = xdg && *xdg ? fs::path(xdg) : fs::path(home ? home : ".") / ".config";
#endif
    return (base / "open-player").string();
}

static std::string in_config(const char* name) { return (fs::path(config_dir()) / name).string(); }
std::string recent_file() { return in_config("recent.txt"); }
std::string settings_file() { return in_config("settings.txt"); }
std::string positions_file() { return in_config("positions.txt"); }
std::string training_file() { return in_config("training.json"); }
std::string stop_file() { return in_config("training.stop"); }
std::string log_file() { return in_config("open-player.log"); }

std::string user_data_dir() {
    const char* xdg = getenv("XDG_DATA_HOME");
#ifdef _WIN32
    if (xdg && *xdg) return (fs::u8path(xdg) / "Open Player").u8string();
    // the real Local AppData folder from Windows, never a relative "." (that could be a video's folder)
    PWSTR local = nullptr;
    fs::path base = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) ? fs::path(local)
                                                                                                : fs::temp_directory_path();
    CoTaskMemFree(local);
    return (base / "Open Player").u8string();
#else
    const char* home = getenv("HOME");
    return ((xdg && *xdg ? fs::path(xdg) : fs::path(home ? home : ".") / ".local" / "share") / "open-player").string();
#endif
}

static std::string in_data(const char* name) { return (fs::u8path(user_data_dir()) / name).u8string(); }
std::string addon_dir() { return in_data("tensorrt"); }
std::string rtx_addon_dir() { return in_data("tensorrt-rtx"); }
std::string training_addon_dir() { return in_data("training"); }
std::string training_work_dir() { return in_data("training-work"); }

static fs::path exe_file() {
#ifdef _WIN32
    static wchar_t buf[32768];  // the longest path Windows allows
    DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    return fs::path(std::wstring(buf, n));
#else
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec);
#endif
}

std::string exe_path() { return exe_file().string(); }  // UTF-8: the manifest sets the code page
std::string program_dir() { return exe_file().parent_path().u8string(); }

bool installed_copy() {
    std::error_code ec;
    return fs::exists(exe_file().parent_path() / "installed.txt", ec);
}

std::string assets_dir() { return assets_dir_from(exe_file().parent_path()); }

std::string assets_dir_from(const fs::path& dir) {
    // the installer puts assets\ beside the program; build/open-player -> assets/, and a multi-config Windows
    // build puts the exe one level deeper (build\Release)
    for (const char* up : {".", "..", "../.."}) {
        std::error_code ec;
        auto a = (dir / up / "assets").lexically_normal();
        if (fs::is_directory(a, ec)) return a.string();
    }
    return (dir / ".." / "assets").lexically_normal().string();
}

int paths_selftest() {
    int fails = 0;
    // the selftest runner's XDG folders win on every platform, so no check touches the user's own files
    check(recent_file().rfind(getenv("XDG_CONFIG_HOME"), 0) == 0 && training_file().rfind(getenv("XDG_CONFIG_HOME"), 0) == 0);
    check(fs::u8path(addon_dir()).parent_path() == fs::u8path(user_data_dir()) &&
          user_data_dir().rfind(getenv("XDG_DATA_HOME"), 0) == 0);
    // the assets folder: next to the program (installed), or above it (build\, build\Release\ in the repo)
    const fs::path t = fs::temp_directory_path() / "op-assets-test";
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t / "app" / "assets"), fs::create_directories(t / "repo" / "assets");
    fs::create_directories(t / "repo" / "build" / "Release");
    check(fs::path(assets_dir_from(t / "app")) == (t / "app" / "assets").lexically_normal());
    check(fs::path(assets_dir_from(t / "repo" / "build")) == (t / "repo" / "assets").lexically_normal());
    check(fs::path(assets_dir_from(t / "repo" / "build" / "Release")) == (t / "repo" / "assets").lexically_normal());
    fs::remove_all(t, ec);
    return fails ? 1 : 0;
}
