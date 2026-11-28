#include "job.h"

#include <chrono>

#include "check.h"

int job_selftest() {
    int fails = 0;
    auto wait_finished = [](Job& j) {
        for (int i = 0; i < 2000 && !j.finished(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return !j.running();
    };
    Job j;
    std::atomic<bool> go{false};
    check(j.start([&](Job& self) {
        self.reporter()(5, 10);
        while (!go) std::this_thread::yield();
        self.error = "e";
        return true;
    }));
    check(!j.start([](Job&) { return true; }));  // one at a time
    while (j.got() != 5) std::this_thread::yield();
    check(j.running() && !j.finished() && j.fraction() == .5f);
    go = true;
    check(wait_finished(j) && j.ok && j.error == "e" && !j.finished());  // finished() says so once

    // cancel: the work sees it and gives up; a new start begins afresh
    check(j.start([](Job& self) {
        while (!self.cancelled()) std::this_thread::yield();
        return false;
    }));
    j.cancel();
    check(wait_finished(j) && !j.ok && j.cancelled());
    check(j.start([](Job&) { return true; }) && wait_finished(j) && j.ok && !j.cancelled() && j.error.empty());
    // stop() cancels and waits, here and in the destructor
    j.start([](Job& self) {
        while (!self.cancelled()) std::this_thread::yield();
        return true;
    });
    j.stop();
    check(!j.running());
    return fails ? 1 : 0;
}
