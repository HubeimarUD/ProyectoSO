#include "coordinator.h"
#include "csv_export.h"
#include "reader.h"
#include "ui.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include <sys/resource.h>
#include <unistd.h>

static void print_usage(const char* prog) {
    std::cerr << "Uso: " << prog
              << " [-m lote|vivo] [-t N] [-l read|mmap] [-e salida.csv] [--texto] archivo1 [archivo2 ...]\n"
              << "  -m       lote (por defecto): procesa el archivo y termina; vivo: sigue el archivo con inotify\n"
              << "  -t N     hilos parseadores por archivo (1 a 16, por defecto 4)\n"
              << "  -l       lector en modo lote: read (por defecto) o mmap\n"
              << "  -e       exporta las metricas finales a un CSV\n"
              << "  --texto  sin panel ncurses: imprime las metricas al terminar (para scripts y valgrind)\n";
}

// Resumen en texto plano (lo mismo que muestra el panel), para --texto y para los scripts de medicion.
static void print_text(const logpulse::GlobalView& g, int num_threads) {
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
}

// Memoria: fallos de pagina y RSS maximo de los trabajadores (RUSAGE_CHILDREN, ya recogidos con
// waitpid) y RSS actual del coordinador segun /proc/self/status. Es lo que compara mmap contra read.
static void print_memory(logpulse::Source src) {
    struct rusage ru;
    std::memset(&ru, 0, sizeof(ru));
    getrusage(RUSAGE_CHILDREN, &ru);

    long vmrss_kb = -1;
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.compare(0, 6, "VmRSS:") == 0) {
            vmrss_kb = std::atol(line.c_str() + 6);
            break;
        }
    }

    std::cout << "Memoria: lector=" << logpulse::source_name(src)
              << " fallos_menores=" << ru.ru_minflt
              << " fallos_mayores=" << ru.ru_majflt
              << " rss_max_trabajador_kb=" << ru.ru_maxrss
              << " vmrss_coordinador_kb=" << vmrss_kb << "\n";
}

int main(int argc, char* argv[]) {
    std::string mode = "lote";
    std::string reader = "read";
    std::string csv_path;
    int num_threads = 4;
    bool text_only = false;
    std::vector<std::string> files;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-m" && i + 1 < argc) {
            mode = argv[++i];
        } else if (arg == "-t" && i + 1 < argc) {
            num_threads = std::atoi(argv[++i]);
        } else if (arg == "-l" && i + 1 < argc) {
            reader = argv[++i];
        } else if (arg == "-e" && i + 1 < argc) {
            csv_path = argv[++i];
        } else if (arg == "--texto") {
            text_only = true;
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

    logpulse::Source src;
    if (mode == "vivo") {
        src = logpulse::Source::Live;
    } else if (mode == "lote") {
        if (!logpulse::parse_source(reader, src)) {
            std::cerr << "-l debe ser read o mmap\n";
            return 1;
        }
    } else {
        std::cerr << "Modo '" << mode << "' no existe: use lote o vivo\n";
        return 1;
    }
    // Sin terminal (salida a un archivo o a una tuberia) no tiene sentido el panel.
    if (!isatty(STDOUT_FILENO)) text_only = true;

    // Etapa 3: un proceso trabajador por archivo; las metricas llegan por memoria compartida.
    logpulse::Coordinator coord;
    if (!coord.start(files, num_threads, src)) {
        std::cerr << "No se pudo iniciar los trabajadores\n";
        return 1;
    }

    int rc = 0;
    if (text_only) {
        bool completed = coord.run_until_done();
        if (!completed) {
            std::cerr << "Interrumpido por senal; cerrando...\n";
            rc = 130;
        }
    } else {
        logpulse::PanelOptions opt;
        opt.threads = num_threads;
        opt.src     = src;
        rc = logpulse::run_panel(coord, opt);      // vuelve con la terminal ya restaurada
    }

    // En modo vivo los trabajadores no terminan solos: se les pide parar y publican lo ultimo.
    coord.stop_workers();
    logpulse::GlobalView g = coord.aggregate(10);

    for (const auto& ev : coord.take_events()) std::cerr << ev << "\n";
    print_text(g, num_threads);
    print_memory(src);

    if (!csv_path.empty()) {
        if (logpulse::export_csv(g, csv_path)) std::cerr << "CSV exportado a " << csv_path << "\n";
        else std::cerr << "No se pudo escribir " << csv_path << "\n";
    }

    coord.shutdown();           // waitpid, munmap, shm_unlink
    return rc;
}
