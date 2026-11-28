#include "profile.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <string>
#include "../platform/os.h"

extern "C" const int recomp_profile_enabled = [] {
    const char *value = recomp_env("PROFILE");
    return value && std::strcmp(value, "1") == 0;
}();
// Generated table supplies names; runtime-only tests need no generated table.
extern "C" __attribute__((weak)) const char *recomp_profile_name(uint32_t) {
    return nullptr;
}
namespace {
struct ThreadState {
    ProfileSlot slot;
    std::vector<uint32_t> stack;
};
// Intentionally process-lifetime: a sampler snapshot can outlive thread exit.
thread_local ThreadState *local = nullptr;
struct State {
    std::atomic<bool> stop{false};
    std::thread sampler;
    std::mutex mutex;
    std::map<uint32_t, uint64_t> counts;
    uint64_t idle = 0;
    double guest_ms = 0;
    uint64_t guest_frames = 0;
};
State &state() {
    static State *s = new State;
    return *s;
}
void print_snapshot() {
    auto rows = profile_snapshot();
    uint64_t idle;
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        idle = state().idle;
    }
    uint64_t total = 0;
    for (auto row : rows)
        total += row.samples;
    fprintf(stderr,
            "profile: 1000 Hz baton-holder wall samples; includes shims/host waits in caller\n");
    fprintf(stderr, "profile: attributed=%llu idle=%llu\n", (unsigned long long)total,
            (unsigned long long)idle);
    // RECOMP_PROFILE_ROWS: how many of the busiest functions (default 30).
    static const size_t shown = [] {
        const char *v = recomp_env("PROFILE_ROWS");
        unsigned long n = v ? std::strtoul(v, nullptr, 10) : 30;
        return (size_t)std::clamp(n, 1ul, 2000ul);
    }();
    for (size_t i = 0; i < rows.size() && i < shown; ++i) {
        auto row = rows[i];
        const char *name = recomp_profile_name(row.index);
        if (!name) {
            fprintf(stderr, "profile: unresolved index=%u samples=%llu\n", row.index,
                    (unsigned long long)row.samples);
            continue;
        }
        fprintf(stderr, "profile: %s %.2f%% %llu\n", name,
                total ? 100.0 * row.samples / total : 0.0, (unsigned long long)row.samples);
    }
    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.guest_frames)
        fprintf(stderr, "profile: guest_ms_per_frame=%.3f\n", s.guest_ms / s.guest_frames);
    else
        fprintf(stderr, "profile: guest_ms_per_frame omitted: no phase stats supplied\n");
}
void report() {
    profile_stop();
    print_snapshot();
}
void start() {
    static const bool started = [] {
        std::atexit(report);
        state().sampler = std::thread([] {
            auto &s = state();
            auto next = std::chrono::steady_clock::now();
            const char *setting = recomp_env("PROFILE_REPORT_MS");
            unsigned long interval = setting ? std::strtoul(setting, nullptr, 10) : 0;
            if (interval)
                interval = std::clamp(interval, 100ul, 3600000ul);
            auto next_report = next + std::chrono::milliseconds(interval);
            while (!s.stop.load(std::memory_order_relaxed)) {
                next += std::chrono::milliseconds(1);
                std::this_thread::sleep_until(next);
                auto *slot = sched_current_holder_slot();
                uint32_t top = slot ? slot->top.load(std::memory_order_relaxed) : PROFILE_IDLE;
                {
                    std::lock_guard<std::mutex> lock(s.mutex);
                    if (top == PROFILE_IDLE)
                        ++s.idle;
                    else
                        ++s.counts[top];
                }
                // A stalled sampler must not manufacture catch-up samples.
                auto now = std::chrono::steady_clock::now();
                if (now > next + std::chrono::milliseconds(1))
                    next = now;
                // Optional live diagnostics for a guest stuck before any
                // frame or normal exit. Snapshot outside the counting lock.
                if (interval && now >= next_report) {
                    print_snapshot();
                    next_report = now + std::chrono::milliseconds(interval);
                }
            }
        });
        return true;
    }();
    (void)started;
}
} // namespace
void profile_note_guest_ms(double milliseconds) {
    if (!recomp_profile_enabled || !std::isfinite(milliseconds) || milliseconds < 0)
        return;
    start();
    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.guest_ms += milliseconds;
    ++s.guest_frames;
}
// Optional focused call tracing uses the generated, stable function names.
// Calls are made while the guest scheduler baton is held. The cache prevents
// symbol searches on hot paths; powers-of-two reports keep output bounded.
void trace_watched_call(uint32_t index, const char *setting) {
    static std::vector<std::string> names = [setting] {
        std::vector<std::string> result;
        std::string input(setting);
        size_t start = 0;
        while (start < input.size() && result.size() < 32) {
            size_t end = input.find(',', start);
            std::string item = input.substr(start, end == std::string::npos ? end : end - start);
            if (!item.empty())
                result.push_back(item);
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        return result;
    }();
    static std::vector<uint8_t> classified;
    static std::vector<uint64_t> counts;
    if (index >= 1000000)
        return;
    if (index >= classified.size()) {
        classified.resize(index + 1);
        counts.resize(index + 1);
    }
    if (!classified[index]) {
        const char *name = recomp_profile_name(index);
        classified[index] = 1;
        if (name)
            for (const auto &part : names)
                if (std::strstr(name, part.c_str())) {
                    classified[index] = 2;
                    break;
                }
    }
    if (classified[index] == 2) {
        uint64_t count = ++counts[index];
        if (!(count & (count - 1)))
            fprintf(stderr, "guest-call-watch %s %llu\n", recomp_profile_name(index),
                    (unsigned long long)count);
    }
}

extern "C" void recomp_profile_push(uint32_t index) {
    if (!recomp_profile_enabled)
        return;
    static const char *watch = recomp_env("CALL_WATCH");
    if (watch && *watch)
        trace_watched_call(index, watch);
    if (!local) {
        local = new ThreadState;
        sched_register_profile_slot(&local->slot);
        start();
    }
    local->stack.push_back(index);
    local->slot.top.store(index, std::memory_order_relaxed);
}
extern "C" uint32_t recomp_profile_depth() {
    if (!recomp_profile_enabled)
        return 0; // nothing pushes, and reading `local` is a thread-local lookup
    return local ? static_cast<uint32_t>(local->stack.size()) : 0;
}
extern "C" void recomp_profile_truncate(uint32_t depth) {
    if (!local)
        return;
    if (depth < local->stack.size())
        local->stack.resize(depth);
    local->slot.top.store(local->stack.empty() ? PROFILE_IDLE : local->stack.back(),
                          std::memory_order_relaxed);
}
extern "C" void recomp_profile_pop() {
    uint32_t depth = recomp_profile_depth();
    if (depth)
        recomp_profile_truncate(depth - 1);
}
void profile_stop() {
    auto &s = state();
    s.stop.store(true, std::memory_order_relaxed);
    if (s.sampler.joinable())
        s.sampler.join();
}
std::vector<ProfileSample> profile_snapshot() {
    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    std::vector<ProfileSample> rows;
    for (auto [index, samples] : s.counts)
        rows.push_back({index, samples});
    std::sort(rows.begin(), rows.end(), [](auto a, auto b) {
        return a.samples != b.samples ? a.samples > b.samples : a.index < b.index;
    });
    return rows;
}
