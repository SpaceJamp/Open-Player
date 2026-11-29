#pragma once
// Training from the player: train.py on the Training add-on's Python, in its own process (no window, none of the
// player's handles), so closing or restarting the player doesn't stop it. The run is recorded on disk (run.txt: its
// process id and start time), so any later player knows it's running, can stop it (a training.stop file next to
// training.json) and, once it has finished, exports its best checkpoint as the Pixel Flow the player loads.
#include <atomic>
#include <string>

#include "job.h"

// train.py's progress, from training.json (training_file())
struct TrainingStatus {
    std::string state, suggest, out, reason;  // state: "training", "finished", "stopped" or "failed" (reason)
    long long step = 0, steps = 0, updated = 0, batch = 0;
    double loss = -1, val_db = 0, best_db = 0, s_per_step = 0, eta_s = 0;
    bool has_val = false;
};
bool parse_training_status(const std::string& json, TrainingStatus& out);  // false: not a status
bool training_stale(const TrainingStatus& t, long long now);  // "training" but silent for 5 minutes: not running


// New: no checkpoint yet. Resume: continue the checkpoint, or another 100000 steps if it has finished.
enum class StartMode { New, Resume };

// "<python>" -u "<scripts>\train.py" "<videos>" --out "<work>\vsr.pt" [--resume "<work>\vsr.pt" --more-if-done 100000]
std::wstring train_command(const std::string& python, const std::string& scripts, const std::string& videos,
                           const std::string& work, StartMode m);
// Starts train.py on videos in training_work_dir(); its output goes to train.log there. Refused while one runs.
bool start_training(const std::string& videos, StartMode m, std::string& error);

struct RunInfo {
    unsigned long pid = 0;
    long long started = 0;  // unix time
};
bool read_run(RunInfo& r);                          // training_work_dir()\run.txt; false: none
void write_run(const RunInfo& r);
void clear_run();
bool process_alive(unsigned long pid, const std::string& exe);  // pid is running and is exe
bool training_alive();  // the player's run (run.txt) is still going
// training.json was written by the run that started at started (not left over from an earlier one)
bool status_current(const TrainingStatus& t, long long started);

void request_stop();                    // writes training.stop; train.py saves and exits at its next step
bool own_run(const TrainingStatus& t);  // t is the player's own run (its out is training_work_dir()\vsr.pt)
std::string train_log();                // training_work_dir()\train.log
bool has_checkpoint();                  // training_work_dir()\vsr.pt exists
bool has_best();                        // training_work_dir()\vsr_best.pt exists
// export.py on a copy of vsr_best.pt, then installed as user_data_dir()\vsr.onnx/vsr.ref (the old pair kept as
// vsr.prev.onnx/vsr.prev.ref)
bool export_and_install(std::string& error);
// Copies an exported vsr_best.onnx/.ref from work into data_dir as vsr.onnx/vsr.ref: the old pair becomes
// vsr.prev.*, and a failure on the way puts it back.
bool install_model(const std::string& work, const std::string& data_dir, std::string& error);
bool start_over(std::string& error);  // deletes training_work_dir(); refused while the run is going
// What the Training tab shows: train.py's status and what the player knows about its own run.
struct TrainingView {
    TrainingStatus status;
    bool known = false;  // training.json was read and is a status
    int video_count = -1;         // videos in the chosen folder; -1: not counted yet
    int addon = 0;                // training_addon_installed(): 0 none, 1 current, 2 outdated
    float addon_progress = -1;    // the add-on's download (< 0: none)
    std::string error;            // the last thing that went wrong here (download, start, export)
    std::string log;              // train.log, named when a run failed
    bool own = false;             // training.json is the player's own run (it may control it)
    bool has_checkpoint = false, has_best = false, exporting = false, gpu_ok = true;
    bool alive = false;    // the player's run is going (its process, from run.txt)
    bool current = false;  // training.json is that run's, not one before it
};

// The player's side of training: the videos folder's count, the add-on's download (then the start it was for),
// the run's supervision and the export of a run that finished, each on a thread of its own when it takes time.
class TrainingSession {
public:
    explicit TrainingSession(bool gpu_ok);
    void set_videos(const std::string& dir);  // the folder to train on: counts its videos
    struct Tick {
        bool read = false;         // training.json and run.txt were read again (once a second)
        bool model_ready = false;  // an export installed a new Pixel Flow: the player loads it by reopening
    };
    Tick tick(double now);  // every pass of the main loop
    void start();           // trains on the folder, downloading the add-on first when it's missing or outdated
    void cancel_addon();
    void use_model();       // exports the best checkpoint as the Pixel Flow the player loads
    void start_over();      // deletes the training so far
    void remove_addon();
    TrainingView view() const;
    bool busy() const;  // something is in progress: its progress moves
    void stop();        // cancels the download and the count, waits for an export; the run itself keeps going

private:
    void start_run(StartMode m);
    std::atomic<int> video_count_{-1};
    std::string videos_;
    StartMode mode_ = StartMode::New;
    double read_at_ = -10;
    TrainingView v_;
    Job addon_job_, export_job_, count_job_;  // last: destroyed (stopped) first, before what their work writes
};
int training_run_selftest();          // part of --uitest; 0 on pass
