#pragma once
#include <chrono>

namespace pusu {
// Diagnostic only: PUSU_LOADING_LOG=<file> appends a millisecond timeline of
// loads and presents. Disabled (no file, no cost beyond one check) by default.
bool loading_trace_enabled() noexcept;
void loading_trace(const char* format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
// Diagnostic: this thread's scheduler counters (/proc/thread-self/schedstat), in milliseconds:
// time on a CPU and time runnable but waiting for one.
struct ThreadSched { double run_ms{},wait_ms{}; };
ThreadSched thread_sched() noexcept;
inline double trace_ms(std::chrono::steady_clock::time_point a,std::chrono::steady_clock::time_point b) noexcept {
    return std::chrono::duration<double,std::milli>(b-a).count();
}
// Logs "<label> <ms>" when the scope took at least `threshold_ms`.
struct LoadingTraceScope {
    const char* label; double threshold_ms;
    std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
    ~LoadingTraceScope() {
        if(!loading_trace_enabled())return;
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        if(ms>=threshold_ms)loading_trace("%s %.1f ms",label,ms);
    }
};
// Accumulated time of many small calls, reported and cleared by take().
struct LoadingTraceTotal {
    double ms{}; unsigned count{};
    struct Add { LoadingTraceTotal& total; std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
        ~Add(){ total.ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count(); ++total.count; } };
};
}
