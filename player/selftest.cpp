// --uitest: every module's own checks, without a window or GPU. The settings and data folders point at a fresh temp
// folder for the whole run, so no check ever reads or writes the user's own files.
#include "selftest.h"

#include <chrono>
#include <filesystem>
#include <string>

#include "addon.h"
#include "captions.h"
#include "check.h"
#include "cmdline.h"
#include "collect.h"
#include "display.h"
#include "job.h"
#include "keepup.h"
#include "logfile.h"
#include "paths.h"
#include "settings.h"
#include "training_addon.h"
#include "training_run.h"
#include "trt_loader.h"
#include "ui.h"
#include "update.h"

int run_selftests() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("op-selftest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));  // ASCII: getenv is narrow
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "config"), fs::create_directories(root / "data");
    int fails = 0;
    {
        ScopedEnv config("XDG_CONFIG_HOME", (root / "config").string()), data("XDG_DATA_HOME", (root / "data").string());
        for (int (*test)() : {paths_selftest, display_selftest, keepup_selftest, job_selftest, cmdline_selftest, ui_selftest, settings_selftest, log_selftest, update_selftest, trt_loader_selftest,
                              addon_selftest, training_addon_selftest, training_run_selftest, captions_selftest,
                              collect_selftest})
            fails += test();
    }
    fs::remove_all(root, ec);
    if (!fails) std::printf("ui checks passed\n");
    return fails ? 1 : 0;
}
