#include "training_run.h"
#include "paths.h"
#include "check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "training_addon.h"
#include "cmdline.h"
#include "training_status_example.h"  // generated from tests/training_status.json

#ifdef _WIN32
#include <windows.h>
// after windows.h
#include <shellapi.h>
#endif

namespace fs = std::filesystem;
// in the work folder: what train.py writes for --out vsr.pt (vsr.pt, vsr_best.pt) and what the player keeps
static constexpr const char *CHECKPOINT = "vsr.pt", *BEST = "vsr_best.pt", *LOG = "train.log";

#ifdef _WIN32
static std::wstring wide(const std::string& u8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), w.data(), n);
    return w;
}
#endif

std::wstring train_command(const std::string& python, const std::string& scripts, const std::string& videos,
                           const std::string& work, StartMode m) {
    const std::string ckpt = (fs::u8path(work) / CHECKPOINT).u8string();
    std::string cmd = quote_arg(python) + " -X utf8 -u " + quote_arg((fs::u8path(scripts) / "train.py").u8string()) + " " +
                      quote_arg(videos) + " --out " + quote_arg(ckpt);
    if (m == StartMode::Resume) cmd += " --resume " + quote_arg(ckpt) + " --more-if-done 100000";
#ifdef _WIN32
    return wide(cmd);
#else
    return std::wstring(cmd.begin(), cmd.end());
#endif
}

#ifdef _WIN32
// Runs a command on the add-on's Python: no window, FFmpeg first on PATH, output appended to train.log. It gets
// only its own log and a NUL input, none of the player's handles: an inherited pipe or log would keep the player
// waiting at exit, or hold its log file open, for as long as training runs.
static HANDLE run_python(const std::wstring& cmd, std::string& error, DWORD* pid = nullptr) {
    fs::path work = fs::u8path(training_work_dir());
    std::error_code ec;
    fs::create_directories(work, ec);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE log = CreateFileW(fs::u8path(train_log()).wstring().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return error = "can't write " + train_log(), nullptr;
    // this process's environment, with the add-on's FFmpeg first on PATH (train.py runs ffmpeg and ffprobe)
    std::wstring env, ff = fs::u8path(training_ffmpeg_dir()).wstring();
    bool had_path = false;
    LPWCH all = GetEnvironmentStringsW();
    for (LPWCH e = all; *e; e += wcslen(e) + 1) {
        std::wstring v = e;
        if (_wcsnicmp(v.c_str(), L"Path=", 5) == 0) v = L"Path=" + ff + L";" + v.substr(5), had_path = true;
        env += v;
        env += L'\0';
    }
    FreeEnvironmentStringsW(all);
    if (!had_path) env += L"Path=" + ff, env += L'\0';
    env += L"PYTHONDONTWRITEBYTECODE=1";  // no __pycache__ in the program folder (the uninstaller wouldn't know it)
    env += L'\0';
    env += L'\0';
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE inherit[] = {log, nul};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> attrs(size);
    auto list = (LPPROC_THREAD_ATTRIBUTE_LIST)attrs.data();
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul, si.StartupInfo.hStdOutput = log, si.StartupInfo.hStdError = log;
    BOOL ok = nul != INVALID_HANDLE_VALUE && InitializeProcThreadAttributeList(list, 1, 0, &size) &&
              UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr,
                                        nullptr);
    if (ok) si.lpAttributeList = list;
    PROCESS_INFORMATION pi{};
    std::wstring line = cmd, exe = fs::u8path(training_python()).wstring();
    ok = ok && CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE,
                              CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, env.data(),
                              work.wstring().c_str(), &si.StartupInfo, &pi);
    if (si.lpAttributeList) DeleteProcThreadAttributeList(list);
    CloseHandle(log);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) return error = "can't start the Training add-on's Python", nullptr;
    CloseHandle(pi.hThread);
    if (pid) *pid = pi.dwProcessId;
    return pi.hProcess;
}
#endif

bool start_training(const std::string& videos, StartMode m, std::string& error) {
#ifdef _WIN32
    if (training_alive()) return error = "training is already running", false;
    if (training_addon_installed() != 1) return error = "the Training add-on is missing or outdated", false;
    const std::string scripts = training_scripts_dir();
    if (!fs::exists(fs::u8path(scripts) / "train.py")) return error = "train.py is missing in " + scripts, false;
    // the scripts folder as it is today (a reinstall elsewhere moves it)
    if (!write_python_pth(training_python_dir(), scripts))
        return error = "can't set up the Training add-on's Python", false;
    DWORD pid = 0;
    HANDLE h = run_python(train_command(training_python(), scripts, videos, training_work_dir(), m), error, &pid);
    if (!h) return false;
    CloseHandle(h);
    write_run({pid, (long long)time(nullptr)});
    return true;
#else
    (void)videos, (void)m;
    return error = "training from the player is Windows-only", false;
#endif
}

static fs::path run_file() { return fs::u8path(training_work_dir()) / "run.txt"; }

bool read_run(RunInfo& r) {
    std::ifstream f(run_file());
    RunInfo v;
    if (!(f >> v.pid >> v.started) || !v.pid) return false;
    r = v;
    return true;
}

void write_run(const RunInfo& r) {
    std::error_code ec;
    fs::create_directories(run_file().parent_path(), ec);
    std::ofstream(run_file()) << r.pid << " " << r.started << "\n";
}

void clear_run() {
    std::error_code ec;
    fs::remove(run_file(), ec);
}

bool process_alive(unsigned long pid, const std::string& exe) {
#ifdef _WIN32
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0, n = 32768;
    std::wstring name(n, L'\0');
    // a process id is reused once its process ends: it must also still be the program we started
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE && QueryFullProcessImageNameW(h, 0, name.data(), &n);
    CloseHandle(h);
    if (!alive) return false;
    name.resize(n);
    std::wstring want = fs::u8path(exe).wstring();
    return CompareStringOrdinal(name.c_str(), -1, want.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    (void)pid, (void)exe;
    return false;
#endif
}

bool training_alive() {
    RunInfo r;
    return read_run(r) && process_alive(r.pid, training_python());
}

bool parse_training_status(const std::string& j, TrainingStatus& out) {
    if (j.size() > (1 << 20)) return false;
    size_t i = 0;
    auto ws = [&] { while (i < j.size() && isspace((unsigned char)j[i])) i++; };
    auto str = [&](std::string& s) {
        if (i >= j.size() || j[i] != '"') return false;
        for (i++; i < j.size() && j[i] != '"'; i++) {
            if (j[i] != '\\') { s += j[i]; continue; }
            if (++i >= j.size()) return false;
            char c = j[i];
            s += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;  // \" \\ \/ as themselves; no \u (UTF-8)
        }
        return i++ < j.size();
    };
    auto skip = [&] {  // a nested array or object, strings included
        int depth = 0;
        do {
            if (i >= j.size()) return false;
            if (j[i] == '"') {
                std::string dummy;
                if (!str(dummy)) return false;
                continue;
            }
            depth += j[i] == '[' || j[i] == '{';
            depth -= j[i] == ']' || j[i] == '}';
            i++;
        } while (depth > 0);
        return true;
    };
    TrainingStatus t;
    ws();
    if (i >= j.size() || j[i++] != '{') return false;
    for (bool first = true;; first = false) {
        ws();
        if (i < j.size() && j[i] == '}' && first) { i++; break; }
        std::string k;
        if (!str(k)) return false;
        ws();
        if (i >= j.size() || j[i++] != ':') return false;
        ws();
        if (i >= j.size()) return false;
        if (j[i] == '"') {
            std::string v;
            if (!str(v)) return false;
            if (v.size() > 512) {  // shown as wrapped text every frame: keep it short, cut between characters
                v.resize(512);
                while (!v.empty() && ((unsigned char)v.back() & 0xC0) == 0x80) v.pop_back();
                if (!v.empty() && ((unsigned char)v.back() & 0x80)) v.pop_back();  // the cut character's first byte
            }
            if (k == "state") t.state = v;
            else if (k == "suggest") t.suggest = v;
            else if (k == "out") t.out = v;
            else if (k == "reason") t.reason = v;
        } else if (j[i] == '[' || j[i] == '{') {
            if (!skip()) return false;
        } else if (!j.compare(i, 4, "null")) {
            i += 4;
        } else if (!j.compare(i, 4, "true") || !j.compare(i, 5, "false")) {
            i += j[i] == 't' ? 4 : 5;
        } else {
            char* end = nullptr;
            double v = strtod(j.c_str() + i, &end);
            if (end == j.c_str() + i || !std::isfinite(v)) return false;
            i = end - j.c_str();
            const double whole = std::clamp(v, -1e15, 1e15);  // a hand-edited 1e300 must not overflow the cast
            if (k == "step") t.step = (long long)whole;
            else if (k == "steps") t.steps = (long long)whole;
            else if (k == "updated") t.updated = (long long)whole;
            else if (k == "batch") t.batch = (long long)whole;
            else if (k == "loss") t.loss = v;
            else if (k == "val_db") t.val_db = v, t.has_val = true;
            else if (k == "best_db") t.best_db = v;
            else if (k == "s_per_step") t.s_per_step = v;
            else if (k == "eta_s") t.eta_s = std::clamp(v, 0.0, 1e9);  // the tab casts it to whole minutes
        }
        ws();
        if (i < j.size() && j[i] == ',') { i++; continue; }
        if (i < j.size() && j[i] == '}') { i++; break; }
        return false;
    }
    if (t.state.empty()) return false;
    out = t;
    return true;
}

bool training_stale(const TrainingStatus& t, long long now) { return t.state == "training" && now - t.updated > 300; }

bool status_current(const TrainingStatus& t, long long started) { return t.updated >= started; }

void request_stop() {
    std::error_code ec;
    fs::create_directories(fs::path(stop_file()).parent_path(), ec);
    std::ofstream(fs::path(stop_file())) << "stop\n";
}

bool own_run(const TrainingStatus& t) {
    if (t.out.empty()) return false;
    auto norm = [](const fs::path& p) {
        std::wstring w = p.lexically_normal().wstring();
        for (auto& c : w) c = c == L'/' ? L'\\' : (wchar_t)towlower(c);
        return w;
    };
    return norm(fs::u8path(t.out)) == norm(fs::u8path(training_work_dir()) / CHECKPOINT);
}

std::string train_log() { return (fs::u8path(training_work_dir()) / LOG).u8string(); }
bool has_checkpoint() {
    std::error_code ec;
    return fs::exists(fs::u8path(training_work_dir()) / CHECKPOINT, ec);
}
bool has_best() {
    std::error_code ec;
    return fs::exists(fs::u8path(training_work_dir()) / BEST, ec);
}

bool install_model(const std::string& work, const std::string& data_dir, std::string& error) {
    fs::path w = fs::u8path(work), d = fs::u8path(data_dir);
    std::error_code ec;
    const char* names[][2] = {{"vsr_best.onnx", "vsr.onnx"}, {"vsr_best.ref", "vsr.ref"}};
    for (auto& n : names)
        if (!fs::exists(w / n[0], ec)) return error = std::string("the export made no ") + n[0], false;
    fs::create_directories(d, ec);
    auto tmp = [&](const char* name) { return fs::path(d / name) += ".tmp"; };
    // the models it replaces are kept, each install's under its own date: one is never lost to the next install
    std::string stamp = std::to_string((long long)time(nullptr));
    while (fs::exists(d / ("vsr.prev-" + stamp + ".onnx"), ec)) stamp += "b";
    auto prev = [&](const char* name) { return d / ("vsr.prev-" + stamp + fs::path(name).extension().string()); };
    auto drop_tmps = [&] {
        for (auto& m : names) fs::remove(tmp(m[1]), ec);
    };
    // both copies first: a failure there leaves the old model untouched
    for (auto& n : names)
        if (!fs::copy_file(w / n[0], tmp(n[1]), fs::copy_options::overwrite_existing, ec))
            return drop_tmps(), error = "can't copy the model into " + d.u8string(), false;
    // then per file: the old one to vsr.prev-<date>.*, the new one in. A failure undoes the files done so far, so the
    // pair is never half new, half old.
    int done = 0;
    for (auto& n : names) {
        std::error_code e1, e2;
        const bool had = fs::exists(d / n[1], e1);
        if (had) fs::rename(d / n[1], prev(n[1]), e1);
        if (!e1) fs::rename(tmp(n[1]), d / n[1], e2);
        if (e1 || e2) {
            if (had && !e1) fs::rename(prev(n[1]), d / n[1], e1);  // this file's old one back
            for (int k = 0; k < done; k++) {                       // and the files before it
                fs::remove(d / names[k][1], e1);
                fs::rename(prev(names[k][1]), d / names[k][1], e1);
            }
            drop_tmps();
            return error = "can't replace " + (d / n[1]).u8string() + " (is it in use?)", false;
        }
        done++;
    }
    // engines built from the old model (a build may have finished after the export wrote its file)
    for (auto& e : fs::directory_iterator(d, ec))
        if (e.path().filename().u8string().rfind("vsr.onnx.", 0) == 0) fs::remove(e.path(), ec);
    return true;
}

bool export_and_install(std::string& error) {
#ifdef _WIN32
    const fs::path best = fs::u8path(training_work_dir()) / BEST;
    std::error_code ec;
    if (!fs::exists(best, ec)) return error = "no model yet: train first", false;
    if (!write_python_pth(training_python_dir(), training_scripts_dir()))
        return error = "can't set up the Training add-on's Python", false;
    // from a copy: train.py replaces vsr_best.pt whenever it improves, and must never find it held open
    const fs::path dir = fs::u8path(training_work_dir()) / "export", copy = dir / BEST;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    if (!fs::copy_file(best, copy, ec)) return error = "can't copy " + best.u8string(), false;
    const std::string cmd = quote_arg(training_python()) + " -X utf8 " +
                            quote_arg((fs::u8path(training_scripts_dir()) / "export.py").u8string()) + " " +
                            quote_arg(copy.u8string());
    HANDLE h = run_python(wide(cmd), error);
    if (!h) return false;
    WaitForSingleObject(h, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(h, &code);
    CloseHandle(h);
    if (code) return error = "the export failed: see " + train_log(), false;
    return install_model(dir.u8string(), user_data_dir(), error);
#else
    return error = "training from the player is Windows-only", false;
#endif
}

bool start_over(std::string& error) {
#ifdef _WIN32
    if (training_alive()) return error = "stop training first", false;
#endif
    std::error_code ec;
    fs::remove_all(fs::u8path(training_work_dir()), ec);
    return ec ? (error = "can't delete " + training_work_dir(), false) : true;
}

TrainingSession::TrainingSession(bool gpu_ok) {
    v_.gpu_ok = gpu_ok, v_.addon = training_addon_installed(), v_.log = train_log();
    v_.has_checkpoint = has_checkpoint(), v_.has_best = has_best();
}

void TrainingSession::set_videos(const std::string& dir) {
    videos_ = dir;
    count_job_.stop();
    video_count_ = -1;
    count_job_.start([this, dir](Job& j) {
        static const char* exts[] = {".mp4", ".mkv", ".webm", ".mov", ".avi", ".m4v", ".ts"};  // what train.py reads
        int n = 0;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(fs::u8path(dir), fs::directory_options::skip_permission_denied, ec);
             !ec && !j.cancelled() && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::string x = it->path().extension().string();
            for (auto& c : x) c = (char)tolower((unsigned char)c);
            for (const char* e : exts) n += x == e;
        }
        if (!j.cancelled()) video_count_ = n;
        return true;
    });
}

void TrainingSession::start_run(StartMode m) {
    std::string err;
    if (start_training(videos_, m, err)) v_.error.clear(), read_at_ = -10;
    else v_.error = "Couldn't start training: " + err;
}

TrainingSession::Tick TrainingSession::tick(double now) {
    Tick t;
    if (addon_job_.finished()) {  // the add-on arrived (or didn't): start the run it was downloaded for
        v_.addon = training_addon_installed();
        if (addon_job_.ok) start_run(mode_);
        else if (!addon_job_.cancelled()) v_.error = "Training add-on: " + addon_job_.error;
    }
    count_job_.finished();
    if (export_job_.finished()) {
        if (export_job_.ok) t.model_ready = true;
        else v_.error = export_job_.error;
    }
    if (now - read_at_ < 1) return t;
    read_at_ = now, t.read = true;
    v_.has_checkpoint = has_checkpoint(), v_.has_best = has_best();
    std::ifstream tf(fs::u8path(training_file()), std::ios::binary);
    std::string text(1 << 20, '\0');
    tf.read(text.data(), (std::streamsize)text.size());
    text.resize((size_t)tf.gcount());
    v_.known = parse_training_status(text, v_.status);
    v_.own = v_.known && own_run(v_.status);
    // the player's own run, from run.txt (any player that started it, before a restart too)
    RunInfo run;
    const bool have_run = read_run(run);
    v_.alive = have_run && process_alive(run.pid, training_python());
    v_.current = have_run && v_.own && status_current(v_.status, run.started);
    if (have_run && !v_.alive) {  // it has ended: how?
        const std::string& st = v_.status.state;
        if (v_.current && st == "finished" && !export_job_.running())  // export it: Pixel Flow just works
            export_job_.start([](Job& j) { return export_and_install(j.error); });
        else if (!(v_.current && (st == "stopped" || st == "failed" || st == "finished")))
            v_.error = "Training stopped unexpectedly; see " + train_log();
        clear_run();
    }
    return t;
}

void TrainingSession::start() {
    if (addon_job_.running() || v_.alive || videos_.empty()) return;
    mode_ = has_checkpoint() ? StartMode::Resume : StartMode::New;
    if (training_addon_installed() == 1) return start_run(mode_);
    v_.error.clear();
    addon_job_.start([](Job& j) { return install_addon(TRAINING_ADDON, j.reporter(), j.cancelled(), j.error); });
}

void TrainingSession::cancel_addon() { addon_job_.cancel(); }

void TrainingSession::use_model() {
    if (export_job_.start([](Job& j) { return export_and_install(j.error); })) v_.error.clear();
}

void TrainingSession::start_over() {
    std::string err;
    if (!::start_over(err)) v_.error = err;
}

void TrainingSession::remove_addon() {
    ::remove_addon(TRAINING_ADDON, training_alive() || export_job_.running());
    v_.addon = training_addon_installed();
}

TrainingView TrainingSession::view() const {
    TrainingView v = v_;
    v.video_count = video_count_;
    v.addon_progress = addon_job_.running() ? addon_job_.fraction() : -1;
    v.exporting = export_job_.running();
    return v;
}

bool TrainingSession::busy() const { return addon_job_.running() || export_job_.running() || count_job_.running(); }

void TrainingSession::stop() {
    addon_job_.stop(), count_job_.stop();
    export_job_.stop();  // an export takes seconds; its model would be half written
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

int training_run_selftest() {
    int fails = 0;
    {  // training.json as train.py writes it
        TrainingStatus t;
        check(parse_training_status(TRAINING_STATUS_EXAMPLE, t) && t.state == "training" && t.step == 42000 &&
              t.steps == 100000 && t.loss == 0.0312 && t.has_val && t.val_db == 1.84 && t.best_db == 1.91 &&
              t.s_per_step == 0.13 && t.eta_s == 7540.0 && t.batch == 4 && t.updated == 1795300000 &&
              t.out == "D:\\Tr\xc3\xa4ning\\vsr.pt" && t.suggest == "plateau: try --fft-loss 0.1");
        TrainingStatus x;  // what it doesn't know (nested too) is skipped
        check(parse_training_status("{\"state\": \"training\", \"extra\": [1, {\"a\": \"}\"}], \"step\": 7}", x) && x.step == 7);
        TrainingStatus n;
        check(parse_training_status("{\"state\": \"finished\", \"step\": 5, \"steps\": 5, \"val_db\": null}", n) &&
              !n.has_val);
        check(!parse_training_status("", n) && !parse_training_status("{\"state\": \"trai", n) &&
              !parse_training_status("junk", n) && !parse_training_status("{\"step\": 5}", n));  // no state
        check(!training_stale(t, 1795300000 + 100) && training_stale(t, 1795300000 + 400) &&
              !training_stale(t, 1795300000 - 3600));  // updated "in the future" (clock set back): running
        TrainingStatus h;  // hand-edited numbers far out of range: clamped, never cast out of range
        check(parse_training_status("{\"state\": \"training\", \"step\": 1e300, \"steps\": -1e300, \"updated\": 1e30, "
                                    "\"eta_s\": 1e300, \"loss\": -1e300}",
                                    h) &&
              h.step > 0 && h.steps <= 0 && h.updated > 0 && h.eta_s <= 1e9 && h.loss < 0);
        TrainingStatus l;  // a huge string is cut, not shown whole
        check(parse_training_status("{\"state\": \"training\", \"suggest\": \"" + std::string(5000, 'x') + "\"}", l) &&
              l.suggest.size() <= 512);
        std::string umlauts;
        for (int i = 0; i < 1001; i++) umlauts += "\xc3\xa4";  // starts the cut at the 2nd byte of an "ä"
        check(parse_training_status("{\"state\": \"x" + umlauts + "\"}", l) && l.state.size() % 2 == 1);
        n.state = "finished";
        check(!training_stale(n, 1795300000 + 400000));
        check(std::filesystem::path(training_file()).filename() == "training.json");
        TrainingStatus f;  // a failed run: its reason and the batch it got to
        check(parse_training_status("{\"state\": \"failed\", \"reason\": \"no usable videos under D:\\\\x\", "
                                    "\"batch\": 4}", f) &&
              f.state == "failed" && f.reason == "no usable videos under D:\\x" && f.batch == 4);
    }
#ifdef _WIN32
    // a videos folder with a space, a non-ASCII letter and a trailing backslash reaches train.py exactly
    const std::string py = "C:\\Users\\Zo\xc3\xab\\AppData\\Local\\Open Player\\training\\python\\python.exe",
                      scripts = "C:\\Program Files\\Open Player\\training", videos = "D:\\My Vids\\Zo\xc3\xab\\",
                      work = "C:\\Users\\Zo\xc3\xab\\AppData\\Local\\Open Player\\training-work";
    auto args = [](const std::wstring& cmd) {
        int n = 0;
        LPWSTR* a = CommandLineToArgvW(cmd.c_str(), &n);
        std::vector<std::wstring> out(a, a + n);
        LocalFree(a);
        return out;
    };
    auto w = [](const std::string& s) { return fs::u8path(s).wstring(); };
    std::vector<std::wstring> base = {w(py), L"-X", L"utf8", L"-u", w(scripts + "\\train.py"), w(videos), L"--out", w(work + "\\vsr.pt")};
    check(args(train_command(py, scripts, videos, work, StartMode::New)) == base);
    auto resume = base;
    resume.insert(resume.end(), {L"--resume", w(work + "\\vsr.pt"), L"--more-if-done", L"100000"});
    check(args(train_command(py, scripts, videos, work, StartMode::Resume)) == resume);

    // the run on disk: whether its process still runs (and is the program it should be), and whose status is whose
    wchar_t me[MAX_PATH];
    GetModuleFileNameW(nullptr, me, MAX_PATH);
    const std::string self = fs::path(me).u8string();
    check(process_alive(GetCurrentProcessId(), self));
    check(!process_alive(GetCurrentProcessId(), "C:\\nowhere\\python.exe"));  // a reused id running something else
    check(!process_alive(0, self) && !process_alive(0xFFFFFFF0u, self));
    TrainingStatus st;
    st.updated = 1000;
    check(status_current(st, 1000) && status_current(st, 990) && !status_current(st, 1001));

    // Stop: training.stop next to training.json (XDG_CONFIG_HOME moves both, as train.py's tests do)
    fs::path cfg = fs::temp_directory_path() / "op-training-run-cfg";
    std::error_code ec;
    fs::remove_all(cfg, ec);
    {
        ScopedEnv config_home("XDG_CONFIG_HOME", cfg.string());
        check(fs::path(stop_file()).filename() == "training.stop" &&
              fs::path(stop_file()).parent_path() == fs::path(training_file()).parent_path());
        request_stop();
        check(fs::exists(stop_file()));
    }
    fs::remove_all(cfg, ec);

    // own_run: only a run whose out is the work folder's vsr.pt (any case, either slash)
    TrainingStatus t;
    t.out = training_work_dir() + "\\vsr.pt";
    check(own_run(t));
    for (auto& c : t.out) c = c == '\\' ? '/' : (char)toupper((unsigned char)c);
    check(own_run(t));
    t.out = "D:\\X\\vsr.pt";
    check(!own_run(t));
    t.out = "";
    check(!own_run(t));

    // installing an exported model: both files replace the old ones, no temp file left
    fs::path tw = fs::temp_directory_path() / fs::u8path("op-zo\xc3\xab-install"), wk = tw / "work", ud = tw / "data";
    fs::remove_all(tw, ec);
    fs::create_directories(wk), fs::create_directories(ud);
    std::ofstream(wk / "vsr_best.onnx") << "ONNX";
    std::ofstream(wk / "vsr_best.ref") << "REF";
    std::ofstream(ud / "vsr.onnx") << "old";
    std::ofstream(ud / "vsr.ref") << "oldref";
    std::string err;
    check(install_model(wk.u8string(), ud.u8string(), err));
    check(slurp(ud / "vsr.onnx") == "ONNX" && slurp(ud / "vsr.ref") == "REF");
    // the model it replaced is kept, never lost (it may be one trained for days)
    auto backups = [&](const char* ext) {  // the replaced models' contents, oldest name first
        std::vector<std::string> v;
        for (auto& e : fs::directory_iterator(ud))
            if (e.path().filename().u8string().rfind("vsr.prev-", 0) == 0 && e.path().extension() == ext) v.push_back(slurp(e.path()));
        return v;
    };
    check(backups(".onnx") == std::vector<std::string>{"old"} && backups(".ref") == std::vector<std::string>{"oldref"});
    // a second install in the same second keeps both earlier models: none is ever lost to the next install
    std::ofstream(ud / "vsr.onnx.1920x1080.win.engine") << "built from the old model";
    check(install_model(wk.u8string(), ud.u8string(), err));
    const auto both = backups(".onnx");
    check(both.size() == 2 && std::count(both.begin(), both.end(), "old") == 1);
    check(!fs::exists(ud / "vsr.onnx.1920x1080.win.engine"));  // an engine from a replaced model goes
    for (auto& e : fs::directory_iterator(ud)) check(e.path().extension() != ".tmp");  // no .tmp left
    // vsr.ref held open without sharing (antivirus, another player): its swap fails after vsr.onnx's, and the
    // pair is put back as it was, never a new .onnx with an old .ref
    std::ofstream(wk / "vsr_best.onnx") << "NEW";
    HANDLE lock = CreateFileW((ud / "vsr.ref").wstring().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    check(lock != INVALID_HANDLE_VALUE);
    check(!install_model(wk.u8string(), ud.u8string(), err));
    CloseHandle(lock);
    check(slurp(ud / "vsr.onnx") == "ONNX" && slurp(ud / "vsr.ref") == "REF");
    check(!fs::exists(ud / "vsr.onnx.tmp") && !fs::exists(ud / "vsr.ref.tmp"));

    // run.txt: written, read back, cleared (in a temp data folder)
    std::optional<ScopedEnv> data_home(std::in_place, "XDG_DATA_HOME", (fs::temp_directory_path() / "op-training-run-ud").string());
    RunInfo ri{1234, 1795300000}, back;
    check(!read_run(back));
    write_run(ri);
    check(read_run(back) && back.pid == 1234 && back.started == 1795300000);
    check(!training_alive());  // 1234 isn't the add-on's python.exe
    clear_run();
    check(!read_run(back));
    fs::remove_all(fs::temp_directory_path() / "op-training-run-ud", ec);
    data_home.reset();
    fs::remove(wk / "vsr_best.ref");
    check(!install_model(wk.u8string(), ud.u8string(), err) && slurp(ud / "vsr.onnx") == "ONNX");  // half export: refused
    fs::remove_all(tw, ec);
#endif
    return fails ? 1 : 0;
}
