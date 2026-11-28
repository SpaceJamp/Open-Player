#pragma once
// One piece of background work (a download, an install, an export, a count) on a thread of its own, started and
// collected by the main loop: start() it, read progress while running(), and when finished() says so (once),
// read ok and error. stop() cancels and waits; the destructor does too.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

class Job {
public:
    Job() = default;
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    ~Job() { stop(); }

    // false (and nothing starts) while it is still running or not yet collected
    bool start(std::function<bool(Job&)> work) {
        if (running()) return false;
        if (thread_.joinable()) thread_.join();
        ok = false, error.clear(), cancel_ = false, done_ = false, got_ = 0, total_ = 0, running_ = true;
        thread_ = std::thread([this, work = std::move(work)] {
            ok = work(*this);
            done_ = true;
        });
        return true;
    }
    bool running() const { return running_; }
    // true once, when the work has ended: it is joined, and ok and error say how it went
    bool finished() {
        if (!running_ || !done_) return false;
        thread_.join();
        running_ = false;
        return true;
    }
    void cancel() { cancel_ = true; }
    void stop() {
        cancel_ = true;
        if (thread_.joinable()) thread_.join();
        running_ = false;
    }

    // for the work
    const std::atomic<bool>& cancelled() const { return cancel_; }
    std::function<void(uint64_t, uint64_t)> reporter() {
        return [this](uint64_t got, uint64_t total) { got_ = got, total_ = total; };
    }
    uint64_t got() const { return got_; }
    uint64_t total() const { return total_; }
    float fraction() const { return total_ ? (float)((double)got_ / total_) : 0; }

    bool ok = false;    // the work's result; read after finished()
    std::string error;  // written by the work; read after finished()

private:
    std::thread thread_;
    std::atomic<bool> running_{false}, done_{false}, cancel_{false};
    std::atomic<uint64_t> got_{0}, total_{0};
};
int job_selftest();  // part of --uitest; 0 on pass
