#include "csv_export.h"

#include <ctime>
#include <fstream>
#include <iomanip>

namespace logpulse {

namespace {

// Las URLs pueden traer comas o comillas: se encierran en comillas y se doblan las internas.
std::string quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += '"';
        out += c;
    }
    out += '"';
    return out;
}

}  // namespace

std::string csv_default_name() {
    std::time_t t = std::time(nullptr);
    std::tm tm_local{};
    localtime_r(&t, &tm_local);
    char buf[64];
    std::strftime(buf, sizeof(buf), "logpulse_%Y%m%d_%H%M%S.csv", &tm_local);
    return buf;
}

bool export_csv(const GlobalView& g, const std::string& path) {
    std::ofstream out(path);
    if (!out.is_open()) return false;

    out << "seccion,clave,valor\n";
    out << "resumen,lineas_leidas,"        << g.lines_read << "\n";
    out << "resumen,peticiones,"           << g.total_requests << "\n";
    out << "resumen,mal_formadas,"         << g.malformed_lines << "\n";
    out << "resumen,bytes,"                << g.total_bytes << "\n";
    out << "resumen,segundos,"             << std::fixed << std::setprecision(3) << g.elapsed_seconds << "\n";
    out << "resumen,peticiones_por_segundo," << std::setprecision(1) << g.requests_per_second << "\n";

    const char* names[5] = {"2xx", "3xx", "4xx", "5xx", "otros"};
    for (int i = 0; i < 5; ++i) out << "codigos," << names[i] << "," << g.status[i] << "\n";

    for (const auto& r : g.top_ips)  out << "top_ips,"  << quote(r.first) << "," << r.second << "\n";
    for (const auto& r : g.top_urls) out << "top_urls," << quote(r.first) << "," << r.second << "\n";
    out << std::setprecision(4);
    for (const auto& r : g.slowest_urls) out << "urls_lentas," << quote(r.first) << "," << r.second << "\n";

    return out.good();
}

}  // namespace logpulse
