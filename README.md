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

## Estado actual: Etapa 4 completada

Archivos y E/S: lector con `mmap` y su medicion contra `read`, modo vivo con `inotify` y rotacion,
panel ncurses con teclado no bloqueante, exportacion CSV y cierre limpio por tecla o por senal.

### Archivos nuevos
* `include/reader.h` y `src/reader.cpp`: las tres fuentes de lineas del pipeline.
  * `ReadSource`: `read()` con bufer de 64 KB. Es el lector por defecto y la linea base de la medicion.
  * `MmapSource`: `open` + `fstat` + `mmap(PROT_READ, MAP_PRIVATE)` + `madvise(MADV_SEQUENTIAL)`. Recorre el mapa con `memchr` y hace `munmap` al terminar.
  * `LiveSource`: `inotify_init1` + `inotify_add_watch` sobre el directorio del log. Espera en `poll()` sobre el descriptor de inotify (sin `sleep`), lee solo los bytes nuevos y detecta la rotacion comparando el inodo del nombre con el del descriptor abierto (`stat` contra `fstat`). Cuando el archivo viejo lleva un segundo sin crecer lo cierra y empieza el nuevo desde cero, asi no se pierden las lineas que el escritor alcanza a meter en el archivo renombrado.
* `include/ui.h` y `src/ui.cpp`: panel ncurses (`initscr`, `cbreak`, `noecho`, `nodelay`, `keypad`). Se redibuja una vez por segundo con `Coordinator::aggregate()` y `read_slot()`. Teclas: `q` sale, `p` congela el dibujo (los trabajadores siguen), `e` exporta a `logpulse_<fecha>.csv`. `KEY_RESIZE` (SIGWINCH) redibuja. `endwin()` corre siempre al salir, tambien con Ctrl+C.
* `include/csv_export.h` y `src/csv_export.cpp`: CSV de tres columnas `seccion,clave,valor` con resumen, codigos, top IPs, top URLs y URLs lentas.
* `scripts/medir_hilos.sh`: lineas por segundo con 1, 2, 4 y 8 hilos -> `resultados/hilos.csv`.
* `scripts/comparar_mmap.sh`: `read` contra `mmap`, tiempo, fallos de pagina y RSS -> `resultados/mmap.csv`.
* `scripts/demo_rotacion.sh`: escribe trafico con `loggen`, rota el archivo como logrotate y dice cuantas lineas escribio para comparar con el panel.

### Cambios en archivos existentes
* `pipeline`: `run_pipeline(LineSource&, hilos, resultado, publish)` generaliza el flujo de la Etapa 2 para cualquier fuente. Cada parseador protege su colector con un mutex (lo toma una vez por lote) y un hilo publicador, con `condition_variable::wait_for` de un segundo, copia las metricas parciales y llama `publish`. `run_batch_pipeline()` sigue existiendo y usa `ReadSource`.
* `coordinator`: `start()` recibe la fuente (`Source::Read`, `Mmap` o `Live`). El trabajador publica en su slot de memoria compartida cada segundo con estado `W_RUNNING` y al final con `W_DONE`. `SIGTERM` en el hijo ya no lo mata de golpe: pone la bandera, el lector para, se unen los hilos y se publica lo ultimo. `stop_workers()` separa el `SIGTERM` + `waitpid` del `shm_unlink`, para poder leer el resultado final antes de borrar la shm.
* `main_stub.cpp`: opciones `-m vivo`, `-l read|mmap`, `-e salida.csv` y `--texto`. Con terminal abre el panel; sin terminal o con `--texto` imprime el resumen en texto. Al final reporta `getrusage(RUSAGE_CHILDREN)` (fallos de pagina menores y mayores, RSS maximo del trabajador) y `VmRSS` de `/proc/self/status`.
* `Makefile`: nuevos fuentes y objetivos `medir`, `comparar` y `tsan`.

### Uso

```
./build/logpulse [-m lote|vivo] [-t N] [-l read|mmap] [-e salida.csv] [--texto] archivo [archivo2 ...]

./build/logpulse -t 4 logs/access_test.log              # lote con panel
./build/logpulse -l mmap --texto logs/access_test.log    # lote con mmap, salida en texto
./build/logpulse -m vivo logs/vivo.log                   # modo vivo; en otra terminal: scripts/demo_rotacion.sh
make medir                                               # resultados/hilos.csv
make comparar                                            # resultados/mmap.csv (con sudo mide con cache fria)
```

### Pruebas realizadas
```
make clean && make                                   # sin advertencias
./build/logpulse --texto -l read logs/access_test.log; ./build/logpulse --texto -l mmap logs/access_test.log
                                                     # mismas metricas con los dos lectores
./build/logpulse -m vivo --texto logs/vivo.log &  scripts/demo_rotacion.sh 3000 3; kill -INT %1
                                                     # lineas leidas = lineas escritas, 0 mal formadas
timeout -s INT 0.4 ./build/logpulse --texto logs/grande.log   # metricas parciales y ls /dev/shm vacio
kill -9 <pid de un trabajador>                       # el otro termina y el panel muestra MURIO por senal 9
```
