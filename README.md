# LogPulse - Analizador de Logs en Tiempo Real (Proyecto Final SO)

Monitor y analizador concurrente de logs de servidores web (formato combinado Apache/Nginx) desarrollado en **C++17** bajo Linux.

## Estado actual: Etapa 1 completada

Los modulos base de generacion, parseo y agregacion de metricas ya estan implementados y verificados sin fugas de memoria (valgrind):

- src/loggen.cpp: Generador independiente de trafico simulado en formato combinado (IP - - [fecha] "METODO URL HTTP/1.1" status bytes "User-Agent" tiempo_respuesta).
  - Opciones: -o <archivo>, -n <lineas>, -r <tasa_por_seg>, --rotar.
- include/parser.h y src/parser.cpp: Parseador tolerante a fallos (logpulse::parse_log_line).
  - Extrae IP, timestamp, metodo, ruta limpia (sin query string ?param=...), codigo HTTP, bytes y tiempo de respuesta opcional.
  - Descarta lineas mal formadas marcando valid = false sin interrumpir la ejecucion.
- include/metrics.h y src/metrics.cpp: Colector y estructuras de metricas (logpulse::MetricsCollector, logpulse::MetricsSnapshot).
  - Contabiliza peticiones totales, RPS, distribucion 2xx/3xx/4xx/5xx, bytes transferidos, lineas mal formadas y rankings Top-N (IPs, URLs mas solicitadas y URLs mas lentas).
  - Incluye merge_from() para combinar resultados parciales de multiples trabajadores.
- src/main_stub.cpp: Programa temporal de verificacion secuencial sobre logs/access_test.log.

## Compilacion y pruebas rapidas

    make        # Compila binarios (build/loggen y build/logpulse)
    make gen    # Genera archivo de prueba de 1,000,000 de lineas en logs/access_test.log
    make run    # Ejecuta prueba actual de parseo y metricas

## Guia para las siguientes etapas

1. Etapa 2 (Lectura y paralelismo / concurrencia):
   - Reemplazar src/main_stub.cpp por el flujo principal del monitor (lectura continua y manejo de rotacion de logs).
   - Distribuir lineas entre hilos o procesos trabajadores usando logpulse::parse_log_line() y un MetricsCollector por trabajador, consolidando luego con merge_from().
  
   ## Estado actual: Etapa 2 completada

El modo lote procesa un archivo con hilos: un hilo lector, un búfer acotado y N hilos parseadores. Está verificado con ThreadSanitizer (sin carreras de datos) y con valgrind (sin fugas).

### Archivos nuevos
* `include/bounded_buffer.h`: `logpulse::BoundedBuffer<T>`, búfer circular acotado (productor-consumidor) con `std::mutex` y dos `std::condition_variable`. `push()` se bloquea si está lleno y `pop()` si está vacío. No hay espera activa ni `sleep()`.
* `include/pipeline.h` y `src/pipeline.cpp`: `logpulse::run_batch_pipeline()`, que arma el flujo completo.
* `src/main_stub.cpp`: cambió de contenido. Ahora es el programa principal con las opciones `-m lote` y `-t N` (1 a 16, por defecto 4).

### Cómo funciona

```
Hilo lector --(lotes de 1024 lineas)--> [BoundedBuffer: mutex + 2 cond] --> N parseadores
                                                                             |  cada uno con su propio MetricsCollector
                                                                             v
                                                           join + merge_from() en un colector final
```

* **Lotes:** por el búfer viajan `std::vector<std::string>` de 1024 líneas, no líneas sueltas, para reducir la contención del mutex.
* **Un colector por parseador:** cada hilo escribe en su propio `MetricsCollector` y la unión se hace con `merge_from()` después del `join`. El único dato compartido entre hilos es el búfer.
* **Terminación ordenada:** al acabar el archivo, el lector envía una "píldora venenosa" por parseador (un lote vacío). Cada parseador termina al recibirla y luego se hace `join` de todos los hilos.

### Interfaz pública

```cpp
#include "pipeline.h"

logpulse::PipelineResult res;
bool ok = logpulse::run_batch_pipeline("logs/access_test.log", /*num_parsers=*/4, res);
// res.collector        -> MetricsCollector ya consolidado
// res.elapsed_seconds  -> tiempo total
// res.lines_read       -> lineas leidas
// auto snap = res.collector.snapshot(res.elapsed_seconds, 10);
```

* `num_parsers` se limita al rango 1 a 16.
* Devuelve `false` si no puede abrir el archivo.
* Es bloqueante: no retorna hasta terminar el archivo y hacer `join` de todos sus hilos.
### Pruebas realizadas
```
make clean && make
make gen
./build/logpulse -t 4
for t in 1 2 4 8; do ./build/logpulse -t $t | tail -n +3 | md5sum; done   # hashes iguales
g++ -std=c++17 -Wall -Wextra -pthread -Iinclude -fsanitize=thread -g -O1 \
    src/main_stub.cpp src/pipeline.cpp src/parser.cpp src/metrics.cpp -o build/logpulse_tsan -lncurses
./build/logpulse_tsan -t 4 logs/small.log      # sin data races
valgrind --leak-check=full ./build/logpulse -t 4 logs/small.log   # 0 errores, sin fugas
3. Etapa 3 (IPC / Memoria compartida y sincronizacion):
   - Exponer el resumen de MetricsSnapshot mediante memoria compartida (shm_open + mmap) y mecanismos de sincronizacion POSIX (sem_open / pthread_mutex_t) segun la arquitectura del equipo.
4. Etapa 4 (Interfaz TUI en terminal y senales):
   - Construir la visualizacion interactiva en tiempo real usando ncurses (ya enlazado con -lncurses en el Makefile) y manejar cierre limpio ante SIGINT/SIGTERM.
