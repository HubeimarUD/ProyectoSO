#include "metrics.h"
#include "pipeline.h"

#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

static void print_usage(const char* prog) {
    std::cerr << "Uso: " << prog
              << " [-m lote|vivo] [-t N] archivo1 [archivo2 ...]\n"
              << "  -t N  hilos parseadores por archivo (1 a 16, por defecto 4)\n";
}

int main(int argc, char* argv[]) {
    std::string mode = "lote";
    int num_threads = 4;
    std::vector<std::string> files;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-m" && i + 1 < argc) {
            mode = argv[++i];
        } else if (arg == "-t" && i + 1 < argc) {
            num_threads = std::atoi(argv[++i]);
        } else if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (!arg.empty() && arg[0] == '-') {
            print_usage(argv[0]);
            return 1;
        } else {
            files.push_back(arg);
        }
    }

    if (num_threads < 1 || num_threads > 16) {
        std::cerr << "-t debe estar entre 1 y 16\n";
        return 1;
    }
    if (files.empty()) {
        files.push_back("logs/access_test.log"); // por defecto, como el stub
    }
    if (mode != "lote") {
        std::cerr << "Modo '" << mode << "' aun no implementado (solo lote).\n";
        return 1;
    }

    logpulse::MetricsCollector total;
    double elapsed = 0.0;
    uint64_t lines = 0;

    // Por ahora, un archivo tras otro. Mas adelante (etapa 3) sera un proceso por archivo.
    for (const auto& f : files) {
        logpulse::PipelineResult res;
        if (!logpulse::run_batch_pipeline(f, num_threads, res)) {
            std::cerr << "No se pudo abrir " << f << "\n";
            return 1;
        }
        total.merge_from(res.collector);
        elapsed += res.elapsed_seconds;
        lines += res.lines_read;
    }

    auto snap = total.snapshot(elapsed, 10);

    std::cout << "Hilos parseadores: " << num_threads
              << " | Lineas leidas: " << lines << "\n";
    std::cout << "Total peticiones: " << snap.total_requests
              << " | Malformadas: " << snap.malformed_lines
              << " | RPS: " << std::fixed << std::setprecision(1) << snap.requests_per_second
              << " | Bytes: " << snap.total_bytes
              << " | Tiempo: " << std::setprecision(3) << snap.elapsed_seconds << " s\n";
    std::cout << "2xx=" << snap.status_2xx << " 3xx=" << snap.status_3xx
              << " 4xx=" << snap.status_4xx << " 5xx=" << snap.status_5xx << "\n";

    std::cout << "Top IPs:\n";
    for (const auto& r : snap.top_ips)
        std::cout << "  " << r.key << " -> " << r.count << "\n";

    std::cout << "Top URLs:\n";
    for (const auto& r : snap.top_urls)
        std::cout << "  " << r.key << " -> " << r.count << "\n";

    std::cout << "Top URLs lentas (promedio seg):\n";
    for (const auto& s : snap.slowest_urls)
        std::cout << "  " << s.url << " -> " << std::setprecision(4) << s.avg_time << "\n";

    return 0;
}
