#pragma once

void pin_to_core_or_abort(int cpu);

// Name the calling thread so it can be identified in perf sched, rtla,
// ftrace and /proc (comm). Linux limits names to 15 characters plus NUL.
// Called once at thread start, outside any measured region. Failure only
// prints a warning: a missing name does not affect the measurement.
void set_current_thread_name(const char* name) noexcept;
