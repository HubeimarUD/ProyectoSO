#ifndef LOGPULSE_PIPELINE_H
#define LOGPULSE_PIPELINE_H

#include "metrics.h"
#include "reader.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace logpulse {

struct PipelineResult {
    MetricsCollector collector;   // métricas ya consolidadas con merge_from()
    double elapsed_seconds = 0.0;
    uint64_t lines_read = 0;
};

// Llamada una vez por segundo (desde un hilo publicador) con las métricas parciales.
using PublishFn = std::function<void(const MetricsSnapshot& parcial, uint64_t lines_read)>;

// Versión general: la fuente de líneas la decide quien llama (read, mmap o modo vivo) y,
// si se pasa `publish`, un hilo publicador entrega métricas parciales cada segundo.
// Devuelve false si la fuente no se pudo abrir.
bool run_pipeline(LineSource& source,
                  int num_parsers,
                  PipelineResult& result,
                  const PublishFn& publish = nullptr,
                  std::size_t buffer_capacity = 64,
                  std::size_t batch_size = 1024);

// Procesa un archivo en modo lote con:
//   1 hilo lector -> búfer acotado -> N hilos parseadores.
// Cada parseador usa su propio MetricsCollector; al final se consolidan.
// Devuelve false si no se pudo abrir el archivo.
// num_parsers se limita al rango 1..16.
bool run_batch_pipeline(const std::string& path,
                        int num_parsers,
                        PipelineResult& result,
                        std::size_t buffer_capacity = 64,
                        std::size_t batch_size = 1024);

} // namespace logpulse

#endif
