#include "coordinator.h"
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
    if (files.empty()) files.push_back("logs/access_test.log");
    if (static_cast<int>(files.size()) > logpulse::MAX_WORKERS) {
        std::cerr << "Maximo " << logpulse::MAX_WORKERS << " archivos\n";
        return 1;
    }
    if (mode != "lote") {
        std::cerr << "Modo '" << mode << "' aun no implementado (solo lote).\n";
        return 1;
    }

    // Etapa 3: un proceso trabajador por archivo; las metricas llegan por memoria compartida.
    logpulse::Coordinator coord;
    if (!coord.start(files, num_threads)) {
        std::cerr << "No se pudo iniciar los trabajadores\n";
        return 1;
    }
    bool completed = coord.run_until_done();

    logpulse::GlobalView g = coord.aggregate(10);

    for (const auto& ev : coord.take_events()) std::cerr << ev << "\n";

    if (!completed) std::cerr << "Interrumpido por senal; cerrando...\n";

    std::cout << "Hilos parseadores: " << num_threads
              << " | Lineas leidas: " << g.lines_read << "\n";
    std::cout << "Total peticiones: " << g.total_requests
              << " | Malformadas: " << g.malformed_lines
              << " | RPS: " << std::fixed << std::setprecision(1) << g.requests_per_second
              << " | Bytes: " << g.total_bytes
              << " | Tiempo: " << std::setprecision(3) << g.elapsed_seconds << " s\n";
    std::cout << "2xx=" << g.status[0] << " 3xx=" << g.status[1]
              << " 4xx=" << g.status[2] << " 5xx=" << g.status[3] << "\n";

    std::cout << "Top IPs:\n";
    for (const auto& r : g.top_ips) std::cout << "  " << r.first << " -> " << r.second << "\n";
    std::cout << "Top URLs:\n";
    for (const auto& r : g.top_urls) std::cout << "  " << r.first << " -> " << r.second << "\n";
    std::cout << "Top URLs lentas (promedio seg):\n";
    for (const auto& s : g.slowest_urls)
        std::cout << "  " << s.first << " -> " << std::setprecision(4) << s.second << "\n";

    coord.shutdown();           // SIGTERM a vivos, waitpid, munmap, shm_unlink
    return completed ? 0 : 130;
}
