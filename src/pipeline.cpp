#include "pipeline.h"

#include "bounded_buffer.h"
#include "parser.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace logpulse {

namespace {

// Unidad de trabajo del búfer: un lote de líneas.
// Pasar lotes (y no líneas sueltas) reduce mucho la contención del mutex.
// Un lote VACÍO es la "píldora venenosa": le dice a un parseador que termine.
using Batch = std::vector<std::string>;

// Colector de un parseador con su mutex. El parseador lo toma una vez por lote;
// el publicador lo toma para copiar las métricas parciales una vez por segundo.
struct ParserSlot {
    MetricsCollector collector;
    std::mutex mtx;
};

} // namespace

bool run_pipeline(LineSource& source,
                  int num_parsers,
                  PipelineResult& result,
                  const PublishFn& publish,
                  std::size_t buffer_capacity,
                  std::size_t batch_size) {
    if (!source.open()) {
        return false;
    }

    num_parsers = std::clamp(num_parsers, 1, 16);
    if (batch_size == 0) batch_size = 1;

    BoundedBuffer<Batch> buffer(buffer_capacity);

    // Un colector por parseador: entre parseadores no se comparten.
    std::vector<std::unique_ptr<ParserSlot>> slots;
    for (int i = 0; i < num_parsers; ++i) {
        slots.push_back(std::make_unique<ParserSlot>());
    }
    std::atomic<uint64_t> lines_read{0};

    auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&t0] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };

    // ---- Hilo lector (productor) ----
    std::thread reader([&] {
        Batch batch;
        batch.reserve(batch_size);
        std::string line;
        while (source.next_line(line)) {
            lines_read.fetch_add(1, std::memory_order_relaxed);
            batch.push_back(std::move(line));
            line.clear();
            if (batch.size() >= batch_size) {
                buffer.push(std::move(batch));
                batch = Batch();
                batch.reserve(batch_size);
            }
        }
        if (!batch.empty()) {
            buffer.push(std::move(batch));
        }
        // Una píldora venenosa por cada parseador.
        for (int i = 0; i < num_parsers; ++i) {
            buffer.push(Batch());
        }
    });

    // ---- Hilos parseadores (consumidores) ----
    std::vector<std::thread> parsers;
    parsers.reserve(static_cast<std::size_t>(num_parsers));
    for (int i = 0; i < num_parsers; ++i) {
        ParserSlot* mine = slots[static_cast<std::size_t>(i)].get();
        parsers.emplace_back([&buffer, mine] {
            for (;;) {
                Batch batch = buffer.pop();
                if (batch.empty()) {
                    break; // píldora venenosa
                }
                std::lock_guard<std::mutex> lk(mine->mtx);
                for (const std::string& line : batch) {
                    ParsedLogEntry parsed = parse_log_line(line);
                    if (parsed.valid) {
                        mine->collector.record_valid_entry(parsed);
                    } else {
                        mine->collector.record_malformed_line();
                    }
                }
            }
        });
    }

    // ---- Hilo publicador (opcional) ----
    // Espera con variable de condición y tope de un segundo; no hay espera activa.
    std::mutex pub_mtx;
    std::condition_variable pub_cv;
    bool done = false;
    std::thread publisher;
    if (publish) {
        publisher = std::thread([&] {
            std::unique_lock<std::mutex> lk(pub_mtx);
            for (;;) {
                pub_cv.wait_for(lk, std::chrono::seconds(1), [&] { return done; });
                if (done) break;
                lk.unlock();
                MetricsCollector partial;
                for (auto& s : slots) {
                    std::lock_guard<std::mutex> g(s->mtx);
                    partial.merge_from(s->collector);
                }
                publish(partial.snapshot(elapsed(), 32), lines_read.load());
                lk.lock();
            }
        });
    }

    // ---- Terminación ordenada ----
    reader.join();
    for (auto& t : parsers) {
        t.join();
    }
    if (publisher.joinable()) {
        {
            std::lock_guard<std::mutex> lk(pub_mtx);
            done = true;
        }
        pub_cv.notify_one();
        publisher.join();
    }

    // Consolidación (ya no hay hilos activos, no hace falta bloqueo).
    for (const auto& s : slots) {
        result.collector.merge_from(s->collector);
    }

    result.elapsed_seconds = elapsed();
    result.lines_read = lines_read.load();
    return true;
}

bool run_batch_pipeline(const std::string& path,
                        int num_parsers,
                        PipelineResult& result,
                        std::size_t buffer_capacity,
                        std::size_t batch_size) {
    ReadSource source(path, nullptr);
    return run_pipeline(source, num_parsers, result, nullptr, buffer_capacity, batch_size);
}

} // namespace logpulse
