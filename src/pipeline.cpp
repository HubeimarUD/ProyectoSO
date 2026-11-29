#include "pipeline.h"

#include "bounded_buffer.h"
#include "parser.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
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

} // namespace

bool run_batch_pipeline(const std::string& path,
                        int num_parsers,
                        PipelineResult& result,
                        std::size_t buffer_capacity,
                        std::size_t batch_size) {
    std::ifstream in(path);
    if (!in.is_open()) {
        return false;
    }

    num_parsers = std::clamp(num_parsers, 1, 16);
    if (batch_size == 0) batch_size = 1;

    BoundedBuffer<Batch> buffer(buffer_capacity);

    // Un colector por parseador: no se comparten, no necesitan mutex.
    std::vector<MetricsCollector> collectors(static_cast<std::size_t>(num_parsers));
    uint64_t lines_read = 0;

    auto t0 = std::chrono::steady_clock::now();

    // ---- Hilo lector (productor) ----
    std::thread reader([&] {
        Batch batch;
        batch.reserve(batch_size);
        std::string line;
        while (std::getline(in, line)) {
            ++lines_read;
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
        MetricsCollector* mine = &collectors[static_cast<std::size_t>(i)];
        parsers.emplace_back([&buffer, mine] {
            for (;;) {
                Batch batch = buffer.pop();
                if (batch.empty()) {
                    break; // píldora venenosa
                }
                for (const std::string& line : batch) {
                    ParsedLogEntry parsed = parse_log_line(line);
                    if (parsed.valid) {
                        mine->record_valid_entry(parsed);
                    } else {
                        mine->record_malformed_line();
                    }
                }
            }
        });
    }

    // ---- Terminación ordenada ----
    reader.join();
    for (auto& t : parsers) {
        t.join();
    }

    // Consolidación (ya no hay hilos activos, no hace falta bloqueo).
    for (const auto& c : collectors) {
        result.collector.merge_from(c);
    }

    auto t1 = std::chrono::steady_clock::now();
    result.elapsed_seconds = std::chrono::duration<double>(t1 - t0).count();
    result.lines_read = lines_read;
    return true;
}

} // namespace logpulse
