#pragma once
// The selftests' shared pieces: check() counts a failure in the enclosing `fails` and says where; ScopedEnv points an
// environment variable somewhere for one block and puts it back, also when a check in between fails.
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

#define check(cond)                                                              \
    do {                                                                         \
        if (!(cond)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond), fails++; \
    } while (0)

class ScopedEnv {
public:
    ScopedEnv(const char* name, const std::string& value) : name_(name) {
        if (const char* v = std::getenv(name)) old_ = v;
        set(value.c_str());
    }
    ~ScopedEnv() { set(old_ ? old_->c_str() : nullptr); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    void set(const char* v) {
#ifdef _WIN32
        _putenv_s(name_, v ? v : "");  // "" removes it
#else
        v ? setenv(name_, v, 1) : unsetenv(name_);
#endif
    }
    const char* name_;
    std::optional<std::string> old_;
};
