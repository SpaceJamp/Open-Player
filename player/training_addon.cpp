#include "training_addon.h"
#include "paths.h"
#include "check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "addon.h"

namespace fs = std::filesystem;

// Python 3.13.17 (the newest 3.13 with an embeddable build), PyTorch 2.15 for CUDA 13.2 and what it, numpy
// and onnx need (pip's resolution for cp313 win_amd64, hashes checked against PyPI's), FFmpeg 9.1 (Gyan's
// essentials build, GPLv3; only ffmpeg.exe and ffprobe.exe are kept). Proven 2026-11-23: tests/train_check.py
// passes and exits cleanly on exactly this set, DataLoader workers and export.py included.
static const std::vector<Pin> PINS = {
    {"https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip",
     "9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38", 11441267, Unpack::Python},
    {"https://download-r2.pytorch.org/whl/cu132/torch-2.15.0%2Bcu132-cp313-cp313-win_amd64.whl",
     "7b54774dedca2a1147f1ae47451d9a8a7e88b80665fc505bf6a4f1f427d21e97", 2108256835, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/05/57/f26eb770c89dd56fe29d6f4458c1c8e496afde034fe74fda403183f11dbc/ml_dtypes-0.7.0-cp313-cp313-win_amd64.whl",
     "8251e1bd8f68ebf9be6b0cad5ff6acee0e1768f2f45d55addda1a727e81503bf", 463435, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/38/ce/102fd4a0b2a6d111a9c86745e084c4c68c0ee020eaa359a03a8d43e4646f/onnx-1.23.2-cp312-abi3-win_amd64.whl",
     "9b382ba898a7c142a0801d03cf04ecabced96c1543c7b643a86f0928143802de", 7872489, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/43/e3/7d92a15f894aa0c9c4b49b8ee9ac9850d6e63b03c9c32c0367a13ae62209/mpmath-1.3.0-py3-none-any.whl",
     "a0b2b9fe80bbcd81a6647ff13108738cfb482d481d826cc0e02f5b35e5c88d2c", 536198, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/45/74/bb9161943fb65caf24e4bb04c788f5c7815e6cb78ac595e7f46781033c82/numpy-2.5.5-cp313-cp313-win_amd64.whl",
     "e0608d1585557b68dcb6a70a41654f7536567960afad79d91752d2863b242b68", 12573354, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/49/d3/b8441a820a491ddfc024b0b0cf0393375b75ea13866d9c66727e54c2fc80/typing_extensions-4.16.0-py3-none-any.whl",
     "481caa481374e813c1b176ada14e97f1f67a4539ce9cfeb3f350d78d6370c2e8", 45571, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/62/a1/3d680cbfd5f4b8f15abc1d571870c5fc3e594bb582bc3b64ea099db13e56/jinja2-3.1.6-py3-none-any.whl",
     "85ece4451f492d0c13c5dd7c13a64681a86afae63a5f347908daf103ce6d2f67", 134899, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/63/34/ba1c580383c9eada3711951fef0795c80b829a078d72188184bcab9dd527/packaging-26.3-py3-none-any.whl",
     "d7193f7c8e4e93f444fde0262bf90af30e16fa0ad0ad44cb553c87339b23cd1c", 129956, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/68/66/870b527908a06c7ec0e91239bd2c4d0bb22921efd4f915428b4e47d461a6/filelock-4.3.0-py3-none-any.whl",
     "f933f39f7e01249a4a49b9abab30edc6d4b874624c3de5dd0b0d137aa8adb979", 244553, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/6c/c0/a98505f18594f1bce828bb159cec0fcf9860562f1a2c85913409fc8f3d9e/fsspec-2026.9.0-py3-none-any.whl",
     "8dd6e646e99ea382bd85f97a45e6b526a442d79423a7dc673f1e2756d05fcb5f", 221738, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/6f/36/163da64de88a13db79214ef75fa041be7fa13bdb42261cf5b7484de14bfb/markupsafe-3.0.4-cp313-cp313-win_amd64.whl",
     "1f1f9477e174582b0a1b583d60b66e1f2cf5d3fe12cee985e4aedf44766600e5", 14313, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/7e/cd/fe58041e9011f307c490e3e17dd48cc516448f7c698a3f2d9d9d65d7e6a8/networkx-3.7-py3-none-any.whl",
     "e3fd2c13a7814cee3746340d8d7f8598a67f16a58bf47fb7f8793fab6efca1b0", 2142205, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/8a/55/b77bda4e5e5f5971fb51b07663694690e9afdb9402136c16a522bd621cad/protobuf-7.36.2-cp310-abi3-win_amd64.whl",
     "a300819d441e078a5608c0d3c709796bb548136058fda017ae51d425b44fd353", 456514, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/a2/09/77d55d46fd61b4a135c444fc97158ef34a095e5681d0a6c10b75bf356191/sympy-1.14.0-py3-none-any.whl",
     "e091cc3e99d2141a0ba2847328f5479b05d94a6635cb96148ccb3f34671bd8f5", 6299353, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/b9/3b/06260997cdc41138e58718588a6c87d0eb342bbe0dda8a6aae91d163c384/onnxscript-0.7.2-py3-none-any.whl",
     "d0e7121c6a1eefd608058928e111cbdb76709f70d269ff0d07aee493bd1d13c9", 754215, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/eb/80/1a63440081d94e25b96be6b29119f41119fe5c9521063edbdb7baeeb9589/onnx_ir-1.1.0-py3-none-any.whl",
     "76cc313a788c073b75271c1b6abb172aaf90fcc6335ed40f9f3238b2064a2fa3", 192241, Unpack::Wheel},
    {"https://files.pythonhosted.org/packages/ef/55/6dc6d6bb953bdfc52519a0059592c52b6e3b8ad51cf8256dffceb55b0610/setuptools-84.2.1-py3-none-any.whl",
     "ca140b45d5325a9478f880e351484f62fef15f336462e449ca0c03c873d589c2", 876263, Unpack::Wheel},
    {"https://github.com/GyanD/codexffmpeg/releases/download/9.1/ffmpeg-9.1-essentials_build.zip",
     "b9bbbb3acece000cbeec994f856649354e52c773807841e78908374b24d658fd", 119467219, Unpack::Ffmpeg},
};

// GitHub hands releases to its asset host
static const std::vector<std::string> HOSTS = {"www.python.org", "files.pythonhosted.org", "download.pytorch.org",
                                               "download-r2.pytorch.org", "github.com",
                                               "release-assets.githubusercontent.com", "objects.githubusercontent.com"};

static bool finish(const fs::path& stage, std::string& error) {
    if (!write_python_pth((stage / "python").u8string(), training_scripts_dir())) return error = "can't set up Python", false;
    std::ofstream(stage / "version.txt") << TRAINING_ADDON_VERSION << "\n";
    return true;
}

const Addon TRAINING_ADDON = {
    "Training add-on",
    training_addon_dir,
    "remove-training.txt",
    PINS,
    HOSTS,
    {"python/python.exe", "python/Lib/site-packages/torch/__init__.py", "python/Lib/site-packages/numpy/__init__.py",
     "python/Lib/site-packages/onnx/__init__.py", "ffmpeg/ffmpeg.exe", "ffmpeg/ffprobe.exe"},
    3300ull << 20,
    finish,
};

int training_addon_installed() {
    std::ifstream f(fs::u8path(training_addon_dir()) / "version.txt");
    int v = -1;
    if (!(f >> v)) return 0;
    return v == TRAINING_ADDON_VERSION ? 1 : 2;
}

std::string training_python_dir() { return (fs::u8path(training_addon_dir()) / "python").u8string(); }
std::string training_python() { return (fs::u8path(training_python_dir()) / "python.exe").u8string(); }
std::string training_ffmpeg_dir() { return (fs::u8path(training_addon_dir()) / "ffmpeg").u8string(); }

std::string training_scripts_dir() {
    fs::path exe = fs::u8path(program_dir());
    std::error_code ec;
    // a developer build only: build-win\ in the repo. An installed copy's parent is a folder other programs share.
    if (!installed_copy() && !fs::exists(exe / "training" / "train.py", ec) && fs::exists(exe.parent_path() / "train.py", ec))
        return exe.parent_path().u8string();
    return (exe / "training").u8string();
}

bool write_python_pth(const std::string& python_dir, const std::string& scripts_dir) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(fs::u8path(python_dir), ec)) {
        if (e.path().extension() != "._pth" && e.path().extension() != ".pth") continue;
        if (e.path().filename().u8string().find("._pth") == std::string::npos) continue;
        // embeddable Python reads only this file for sys.path (no PYTHONPATH, not even the script's folder)
        std::string zip = e.path().stem().u8string() + ".zip";
        fs::path tmp = e.path();
        tmp += ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary);
            f << zip << "\n.\nLib\\site-packages\n" << scripts_dir << "\nimport site\n";
            if (!f) return false;
        }
        fs::rename(tmp, e.path(), ec);
        return !ec;
    }
    return false;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static constexpr uint32_t PINS_HASH_V1 = 2012712321u;  // FNV-1a of the pins' SHA-256s

int training_addon_selftest() {
    int fails = 0;

    // the pins: every one https with a SHA-256; exactly one Python and one FFmpeg
    int py = 0, ff = 0;
    for (auto& p : TRAINING_ADDON.pins) {
        check(std::string(p.url).rfind("https://", 0) == 0 && std::string(p.sha256).size() == 64 && p.size > 0);
        py += p.unpack == Unpack::Python, ff += p.unpack == Unpack::Ffmpeg;
    }
    check(py == 1 && ff == 1);
    // TRAINING_ADDON_VERSION belongs to exactly these pins: change one, raise the version and record its hash here
    uint32_t h = 2166136261u;
    for (auto& p : TRAINING_ADDON.pins)
        for (const char* c = p.sha256; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    check(TRAINING_ADDON_VERSION == 1 && h == PINS_HASH_V1);
    if (h != PINS_HASH_V1) printf("  (pins hash %u)\n", h);
#ifdef _WIN32
    fs::path base = fs::temp_directory_path() / fs::u8path("op-zo\xc3\xab-training-test");
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    fs::path into = base / "training.new";
    // the embeddable Python's ._pth is pointed at its packages and the scripts
    fs::create_directories(into / "python");
    std::ofstream(into / "python" / "python313._pth") << "python313.zip\n.\n#import site\n";
    check(write_python_pth((into / "python").u8string(), "D:\\Open Player\\training"));
    std::string pth = slurp(into / "python" / "python313._pth");
    check(pth.find("python313.zip\n") != std::string::npos && pth.find("Lib\\site-packages\n") != std::string::npos);
    check(pth.find("D:\\Open Player\\training\n") != std::string::npos && pth.find("\nimport site") != std::string::npos);
    check(pth.find("#import site") == std::string::npos);

    // version.txt says which pins the installed add-on has (training_addon_installed reads user_data_dir())
    fs::path ud = fs::temp_directory_path() / "op-training-ud";  // ASCII: getenv hands back narrow strings
    fs::remove_all(ud, ec);
    ScopedEnv data_home("XDG_DATA_HOME", ud.string());
    check(training_addon_installed() == 0);
    fs::create_directories(fs::u8path(training_addon_dir()));
    check(training_addon_installed() == 0);  // a folder without version.txt is not an add-on
    std::ofstream(fs::u8path(training_addon_dir()) / "version.txt") << TRAINING_ADDON_VERSION << "\n";
    check(training_addon_installed() == 1);
    std::ofstream(fs::u8path(training_addon_dir()) / "version.txt") << TRAINING_ADDON_VERSION - 1 << "\n";
    check(training_addon_installed() == 2);
    check(training_python() == (fs::u8path(training_addon_dir()) / "python" / "python.exe").u8string());
    fs::remove_all(ud, ec);
    fs::remove_all(base, ec);
#endif
    return fails ? 1 : 0;
}
