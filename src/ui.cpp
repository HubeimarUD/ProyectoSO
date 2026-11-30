#include "ui.h"

#include "csv_export.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include <ncurses.h>

namespace logpulse {

namespace {

constexpr std::size_t TOP_N        = 10;
constexpr std::size_t MAX_EVENTS   = 4;
constexpr int         POLL_MS      = 200;    // tope de cada espera: asi las teclas responden rapido

// Restaura la terminal al salir del alcance, pase lo que pase (q, Ctrl+C, SIGTERM).
struct CursesSession {
    CursesSession() {
        initscr();
        cbreak();
        noecho();
        keypad(stdscr, TRUE);
        nodelay(stdscr, TRUE);      // getch() no bloquea
        curs_set(0);
    }
    ~CursesSession() { endwin(); }
};

std::string human_bytes(uint64_t b) {
    const char* unit[] = {"B", "KB", "MB", "GB", "TB"};
    double v = static_cast<double>(b);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    char buf[32];
    std::snprintf(buf, sizeof(buf), u == 0 ? "%.0f %s" : "%.1f %s", v, unit[u]);
    return buf;
}

std::string fit(const std::string& s, int width) {
    if (width <= 0) return "";
    if (static_cast<int>(s.size()) <= width) return s;
    if (width <= 3) return s.substr(0, static_cast<std::size_t>(width));
    return s.substr(0, static_cast<std::size_t>(width - 3)) + "...";
}

void put(int row, int col, const std::string& s, int width, bool bold = false) {
    if (row < 0 || row >= LINES || col >= COLS) return;
    if (bold) attron(A_BOLD);
    mvaddnstr(row, col, fit(s, width).c_str(), width);
    if (bold) attroff(A_BOLD);
}

const char* state_name(int32_t st) {
    switch (st) {
        case W_RUNNING: return "en curso";
        case W_DONE:    return "terminado";
        case W_ERROR:   return "error";
        case W_DEAD:    return "MUERTO";
        default:        return "inactivo";
    }
}

std::string pct(uint64_t part, uint64_t total) {
    char buf[16];
    double p = total ? 100.0 * static_cast<double>(part) / static_cast<double>(total) : 0.0;
    std::snprintf(buf, sizeof(buf), "%5.1f%%", p);
    return buf;
}

void draw(Coordinator& coord, const GlobalView& g, const PanelOptions& opt,
          const std::deque<std::string>& events, const std::string& notice,
          bool paused, bool finished) {
    erase();
    const int w = COLS;
    char buf[512];

    std::snprintf(buf, sizeof(buf), "LogPulse   modo %s   lector %s   hilos %d   trabajadores %d",
                  opt.src == Source::Live ? "vivo" : "lote", source_name(opt.src),
                  opt.threads, coord.n_workers());
    put(0, 0, buf, w, true);
    if (paused)        put(0, w - 10, "[PAUSADO]", 10, true);
    else if (finished) put(0, w - 12, "[TERMINADO]", 12, true);
    put(1, 0, std::string(static_cast<std::size_t>(w), '-'), w);

    std::snprintf(buf, sizeof(buf),
                  "Lineas %llu   Peticiones %llu   Pet/s %.0f   Bytes %s   Mal formadas %llu   Tiempo %.1f s",
                  static_cast<unsigned long long>(g.lines_read),
                  static_cast<unsigned long long>(g.total_requests),
                  g.requests_per_second, human_bytes(g.total_bytes).c_str(),
                  static_cast<unsigned long long>(g.malformed_lines), g.elapsed_seconds);
    put(2, 0, buf, w);

    std::snprintf(buf, sizeof(buf), "Codigos   2xx %llu (%s)   3xx %llu (%s)   4xx %llu (%s)   5xx %llu (%s)   otros %llu",
                  static_cast<unsigned long long>(g.status[0]), pct(g.status[0], g.total_requests).c_str(),
                  static_cast<unsigned long long>(g.status[1]), pct(g.status[1], g.total_requests).c_str(),
                  static_cast<unsigned long long>(g.status[2]), pct(g.status[2], g.total_requests).c_str(),
                  static_cast<unsigned long long>(g.status[3]), pct(g.status[3], g.total_requests).c_str(),
                  static_cast<unsigned long long>(g.status[4]));
    put(3, 0, buf, w);

    // Tres columnas de top 10
    const int colw = w / 3;
    const int c0 = 0, c1 = colw, c2 = 2 * colw;
    put(5, c0, "Top IPs", colw - 1, true);
    put(5, c1, "Top URLs", colw - 1, true);
    put(5, c2, "URLs mas lentas (seg promedio)", colw - 1, true);
    for (std::size_t i = 0; i < TOP_N; ++i) {
        int row = 6 + static_cast<int>(i);
        if (i < g.top_ips.size()) {
            std::snprintf(buf, sizeof(buf), "%2zu. %-18s %llu", i + 1, g.top_ips[i].first.c_str(),
                          static_cast<unsigned long long>(g.top_ips[i].second));
            put(row, c0, buf, colw - 1);
        }
        if (i < g.top_urls.size()) {
            std::snprintf(buf, sizeof(buf), "%2zu. %llu  %s", i + 1,
                          static_cast<unsigned long long>(g.top_urls[i].second), g.top_urls[i].first.c_str());
            put(row, c1, buf, colw - 1);
        }
        if (i < g.slowest_urls.size()) {
            std::snprintf(buf, sizeof(buf), "%2zu. %.4f  %s", i + 1, g.slowest_urls[i].second,
                          g.slowest_urls[i].first.c_str());
            put(row, c2, buf, colw - 1);
        }
    }

    // Estado de cada trabajador (proceso)
    int row = 6 + static_cast<int>(TOP_N) + 1;
    put(row++, 0, "Trabajadores", w, true);
    for (int i = 0; i < coord.n_workers(); ++i) {
        WorkerSlot s;
        if (!coord.read_slot(i, s)) {
            std::snprintf(buf, sizeof(buf), " [%d] ocupado, reintentando", i);
        } else {
            std::snprintf(buf, sizeof(buf), " [%d] pid %-7d %-10s lineas %-12llu %s", i,
                          static_cast<int>(s.pid), state_name(s.state),
                          static_cast<unsigned long long>(s.lines_read), s.file);
        }
        put(row++, 0, buf, w);
    }

    // Ultimos mensajes de la tuberia de estado y de SIGCHLD
    ++row;
    put(row++, 0, "Eventos", w, true);
    for (const auto& e : events) put(row++, 0, " " + e, w);

    put(LINES - 2, 0, notice, w);
    put(LINES - 1, 0, finished ? "q salir   e exportar CSV"
                               : "q salir   p pausar/reanudar   e exportar CSV", w, true);
    refresh();
}

}  // namespace

int run_panel(Coordinator& coord, const PanelOptions& opt) {
    CursesSession curses;

    std::deque<std::string> events;
    std::string notice;
    GlobalView  view;
    bool paused = false, finished = false, quit = false, force = true;
    auto last_draw = std::chrono::steady_clock::now();

    while (!quit && !g_terminate) {
        coord.wait_events(POLL_MS);            // tuberia + SIGCHLD; es la unica espera del bucle
        for (const auto& e : coord.take_events()) {
            events.push_back(e);
            if (events.size() > MAX_EVENTS) events.pop_front();
            force = true;
        }
        if (!finished && coord.all_finished()) {
            finished = true;
            paused   = false;
            force    = true;
        }

        int ch;
        while ((ch = getch()) != ERR) {
            switch (ch) {
                case 'q': case 'Q':
                    quit = true;
                    break;
                case 'p': case 'P':
                    if (!finished) {
                        paused = !paused;
                        notice = paused ? "Panel en pausa: los trabajadores siguen procesando" : "";
                        force  = true;
                    }
                    break;
                case 'e': case 'E': {
                    GlobalView now = coord.aggregate(TOP_N);
                    std::string name = csv_default_name();
                    notice = export_csv(now, name) ? "Exportado " + name : "No se pudo escribir " + name;
                    force  = true;
                    break;
                }
                case KEY_RESIZE:                 // SIGWINCH: ncurses lo convierte en esta tecla
                    clear();
                    force = true;
                    break;
                default:
                    break;
            }
        }
        if (quit) break;

        auto now = std::chrono::steady_clock::now();
        bool tick = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_draw).count() >= 1000;
        if (force || (tick && !paused)) {
            if (!paused) view = coord.aggregate(TOP_N);
            draw(coord, view, opt, events, notice, paused, finished);
            last_draw = now;
            force = false;
        }
    }

    return g_terminate ? 130 : 0;
}

}  // namespace logpulse
