#pragma once
#include "coordinator.h"

#include <string>

namespace logpulse {

// Escribe las metricas globales en un CSV de tres columnas: seccion,clave,valor.
// Secciones: resumen, codigos, top_ips, top_urls, urls_lentas. Devuelve false si no pudo escribir.
bool export_csv(const GlobalView& g, const std::string& path);

// Nombre con fecha y hora para la tecla e: logpulse_AAAAMMDD_HHMMSS.csv
std::string csv_default_name();

}  // namespace logpulse
