# SPSC Lock-Free Queue in C++

A fixed-capacity, cache-aware Single-Producer / Single-Consumer (SPSC) queue implemented in modern C++20.

The project focuses on understanding the fundamentals behind low-latency concurrent data structures:
- `std::atomic`
- C++ memory ordering
- acquire/release synchronization
- ring-buffer indexing
- cache-line separation and false sharing
- manual object lifetime management
- CPU affinity
- TSC-based latency measurement
- percentile-based benchmark analysis

## SPSC Design

The queue is designed for exactly one producer thread and one consumer thread.

The producer exclusively owns `tail_`, while the consumer exclusively owns `head_`. Because there is only one writer for each index, the implementation does not need CAS-based coordination such as `compare_exchange`.

The queue uses monotonically increasing head/tail counters and maps them to ring-buffer slots with:
```text
index & (capacity - 1)
```

Therefore the capacity is required to be a power of two.

## Memory Ordering

The implementation intentionally uses different memory orders depending on ownership and synchronization requirements:
- `relaxed` for owner-local index accesses
- `release` when publishing a newly constructed element or a newly freed slot
- `acquire` when observing the remote index before using the corresponding memory

The important synchronization paths are:

```text
Producer                         Consumer

construct T
    |
    | tail.store(release)
    v
                            tail.load(acquire)
                                  |
                                  v
                               read T

and:

```text
Consumer                         Producer

destroy T
    |
    | head.store(release)
    v
                            head.load(acquire)
                                  |
                                  v
                              reuse slot
```

The queue also caches the remote index locally so that an atomic load of the remote cache line is only required when the cached state indicates that the queue may be full or empty.

Each shared index and each private cached copy sits on its own 64-byte cache line:

```text
offset   0  buffer_       slots
offset  64  tail_         written by producer, read by consumer
offset 128  head_cached_  producer only
offset 192  head_         written by consumer, read by producer
offset 256  tail_cached_  consumer only
```

The cached copies used to share a line with the index the other side reads, so every remote read of that index took the line away from its owner (false sharing, found with `perf c2c`). Giving them their own lines raised throughput by 4.7 %.

## Benchmark

The benchmark contains separate tests for:
- Latency / RTT using two SPSC queues in a ping-pong configuration
- Throughput using one producer and one consumer in a streaming configuration

The benchmark includes:
- CPU affinity
- warm-up phases
- repeated runs
- ordered TSC reads
- TSC_AUX consistency checking
- P50 / P90 / P99 / P99.9 / P99.99 / Max latency statistics

Benchmark results are intentionally documented separately from the implementation details.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

### Run:
```bash
./build/spsc_benchmark   # latency (5 runs) + throughput (5 runs)
./build/spsc_profile     # 30 s throughput hot path, for perf record / perf stat
```

### Tests can be enabled with:
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

## Project Structure

```text
.
├── CMakeLists.txt
├── include/
│   ├── spsc_queue.h
│   ├── cpu_affinity.h
│   └── tsc.h
├── src/
│   ├── cpu_affinity.cpp
│   └── tsc.cpp
├── benchmark/
│   ├── benchmark_config.h
│   ├── latency_benchmark.h
│   ├── latency_benchmark.cpp
│   ├── throughput_benchmark.h
│   ├── throughput_benchmark.cpp
│   ├── throughput_profile.cpp
│   └── main.cpp
└── tests/
    ├── CMakeLists.txt
    └── spsc_queue_tests.cpp
```

## 📊 Benchmark Results

> [!NOTE]
> **Configuration:** AMD Ryzen 7 7840HS (Zen 4, 8 cores / 16 threads, one CCX, 16 MiB L3), laptop on AC power, Linux 7.0, GCC 13.3 with `-O3 -march=native`, amd-pstate EPP `power`. Producer pinned to **CPU 2**, consumer to **CPU 4**. Latency is the **round-trip time (RTT)** through two queues of capacity 2 in a ping-pong setup, timed with `rdtscp` + `lfence` (TSC 3.793 GHz).

### Method

- **Protocol:** 5 separate processes, each running 5 latency runs (10M warm-up + 2M measured round trips) and 5 throughput runs (5M warm-up + 50M measured operations).
- **Reported value:** the median of the 5 process medians, with the min–max range of the process medians in parentheses. A change counts as real only when the ranges do not overlap.
- **Quiet desktop:** browser, video, audio and monitoring tools (including `btop`) closed. Background load measurably changes the tail.
- **Resolution:** the TSC on this machine advances in 38-tick steps (10 ns), so P50 is a 10 ns bucket. The mean shows smaller changes.

### Results (cumulative)

Each column adds one change to the previous one.

| Metric | Baseline | + `nohz_full` + `rcu_nocbs` | + private cached indices on own lines | + harness pointer capture |
| :--- | :---: | :---: | :---: | :---: |
| **Mean** | 167.9 ns (162–171) | 161.7 ns (161–162) | 158.0 ns (145–158) | **152.5 ns** (150–155) |
| **P50** | 160 / 170 ns | 160 ns | 160 ns (3/5) | **150 ns** (4/5) |
| **P99.9** | 641 ns (361–741) | 761 ns (471–972) | 521 ns (441–781) | 601 ns (531–641) |
| **P99.99** | 2.27 µs (2.15–2.51) | 1.77 µs (1.65–1.81) | 1.56 µs (1.38–1.69) | **1.58 µs** (0.84–1.59) |
| **Max** | 37.9 µs (25.3–42.8) | 5.7 µs (5.1–13.0) | 5.1 µs (4.0–6.5) | **5.4 µs** (2.1–14.6) |
| **Throughput** | 152.19 Mmsg/s (151.8–152.6) | 154.47 (146.7–156.8) | 161.69 (160.6–166.8) | **163.01 Mmsg/s** (158.5–163.9) |

| Code | Commit |
| :--- | :--- |
| Baseline and `nohz_full` columns | `a5e064b` |
| Private cached indices on own lines | `875c7a2` |
| Harness pointer capture | `a437cdb` |

**Where the gains come from**

- **Tail (Max −86 %, P99.99 −30 %):** `nohz_full=2,4 rcu_nocbs=2,4` stops the 1000 Hz scheduler tick on the measured CPUs and moves RCU callbacks off them. This is boot configuration, not code.
- **Throughput (+7.1 %):** moving the private cached indices to their own cache lines removed false sharing on the index lines.
- **Mean / P50 (−9.2 %):** spread across all three changes. The last change fixes false sharing inside the benchmark harness (the consumer read queue pointers from the main thread's stack), so its share is a measurement artefact removed, not a queue improvement.

**Caveats**

- **P99.9 is not reliable here:** within one process it swings between ~0.35 and ~1.1 µs from run to run, because the threshold falls on a flat part of the distribution. Use P99.99 and the mean to compare configurations.
- **Timer cost:** an empty timed interval (two back-to-back timer reads) costs ~61 ns with an inline `rdtscp` + `lfence` and ~67 ns through the out-of-line `rdtscp_ordered()` the harness uses. The absolute RTT numbers include up to that much timer cost; comparisons between configurations are unaffected because the cost is constant.
- **Scope:** these numbers belong to this machine and configuration. They are not universal or production-HFT performance claims.

### Reproducing

1. **Boot parameters** (only for the `nohz_full` columns; revert by removing them and running `update-grub` again):
   ```bash
   sudo cp /etc/default/grub /etc/default/grub.bak
   # add to GRUB_CMDLINE_LINUX_DEFAULT:  nohz_full=2,4 rcu_nocbs=2,4
   sudo update-grub && sudo reboot
   cat /sys/devices/system/cpu/nohz_full   # expect: 2,4
   ```
   Pick CPUs that match `ProducerCpu` / `ConsumerCpu` in `benchmark/benchmark_config.h` and keep CPU 0 as a housekeeping CPU.
2. **Build** in Release (see [Build](#build)).
3. **Close** the browser, media players and monitoring tools.
4. **Run 5 processes:**
   ```bash
   mkdir -p results/run && for i in 1 2 3 4 5; do ./build/spsc_benchmark > results/run/run_$i.txt; done
   ```
5. **Report** the median of the 5 per-process medians and the min–max range.

## Notes

This project is primarily a learning and experimentation project focused on low-latency C++ and lock-free programming. The benchmark numbers should be interpreted together with their exact hardware, compiler, operating-system, and benchmark configuration.
