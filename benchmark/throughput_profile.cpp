#include "cpu_affinity.h"
#include "spsc_queue.h"
#include "benchmark_config.h"

#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::seconds ProfileDuration{30};
constexpr std::uint64_t TimeCheckBatch = 4096;

} // namespace

int main()
{
    using Queue = SPSCQueue<
        std::uint64_t,
        benchmark::ThroughputQueueCapacity
    >;

    auto queue = std::make_unique<Queue>();

    std::barrier<> phase_barrier(2);
    std::atomic<bool> producer_done{false};

    std::uint64_t produced = 0;
    std::uint64_t consumed = 0;

    Clock::time_point start_time;
    Clock::time_point end_time;

    std::cout
        << "=========================================================\n"
        << "             SPSC 30-SECOND PROFILE WORKLOAD\n"
        << "=========================================================\n"
        << "Producer CPU          : " << benchmark::ProducerCpu << '\n'
        << "Consumer CPU          : " << benchmark::ConsumerCpu << '\n'
        << "Queue capacity        : " << benchmark::ThroughputQueueCapacity << '\n'
        << "Warm-up operations    : " << benchmark::ThroughputWarmupOps << '\n'
        << "Profile duration      : " << ProfileDuration.count() << " s\n"
        << "=========================================================\n\n";

    std::thread consumer([&] {
        pin_to_core_or_abort(benchmark::ConsumerCpu);
        set_current_thread_name("prof-consumer");

        std::uint64_t value = 0;

        // Warm-up: keep the same producer/consumer pattern as the
        // throughput benchmark before entering the profiling window.
        for (std::uint64_t i = 0; i < benchmark::ThroughputWarmupOps; ++i) {
            while (!queue->try_pop(value)) {
            }

            if (value != i) {
                std::abort();
            }
        }

        phase_barrier.arrive_and_wait();

        std::uint64_t expected = 0;

        // Drain messages while the producer is active.
        //
        // A failed pop followed by producer_done == true is NOT enough to
        // stop: the producer may push its last items and set the flag
        // between our failed pop and the flag load. So once the flag is
        // seen, drain again. The acquire load of producer_done synchronizes
        // with the producer's release store, which is sequenced after its
        // final tail_ store, so this final drain sees every pushed item.
        for (;;) {
            if (queue->try_pop(value)) {
                if (value != expected) {
                    std::abort();
                }

                ++expected;
                continue;
            }

            if (producer_done.load(std::memory_order_acquire)) {
                while (queue->try_pop(value)) {
                    if (value != expected) {
                        std::abort();
                    }

                    ++expected;
                }

                break;
            }
        }

        consumed = expected;
        end_time = Clock::now();
    });

    std::thread producer([&] {
        pin_to_core_or_abort(benchmark::ProducerCpu);
        set_current_thread_name("prof-producer");

        for (std::uint64_t i = 0; i < benchmark::ThroughputWarmupOps; ++i) {
            while (!queue->try_push(i)) {
            }
        }

        phase_barrier.arrive_and_wait();

        start_time = Clock::now();
        const auto deadline = start_time + ProfileDuration;

        std::uint64_t sequence = 0;

        // Check the wall clock once per batch instead of once per message so
        // the profiling workload stays close to the original hot path.
        for (;;) {
            for (std::uint64_t i = 0; i < TimeCheckBatch; ++i) {
                while (!queue->try_push(sequence)) {
                }

                ++sequence;
            }

            if (Clock::now() >= deadline) {
                break;
            }
        }

        produced = sequence;
        producer_done.store(true, std::memory_order_release);
    });

    producer.join();
    consumer.join();

    if (produced != consumed) {
        std::cerr
            << "Profile invalid: produced=" << produced
            << ", consumed=" << consumed << '\n';
        return 1;
    }

    const std::chrono::duration<double> elapsed = end_time - start_time;
    const double million_messages_per_second =
        (static_cast<double>(consumed) / elapsed.count()) / 1'000'000.0;

    std::cout
        << "Profile complete\n"
        << "  Successful transfers : " << consumed << '\n'
        << "  Actual elapsed        : "
        << std::fixed << std::setprecision(6)
        << elapsed.count() << " s\n"
        << "  Throughput            : "
        << std::fixed << std::setprecision(2)
        << million_messages_per_second << " Mmsg/s\n";

    return 0;
}
