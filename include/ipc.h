#pragma once
// Estructuras compartidas entre el coordinador y los trabajadores.
// Todo es POD de tamano fijo: nada de std::string/std::vector dentro de shm.
#include <semaphore.h>
#include <sys/types.h>
#include <cstddef>
#include <cstdint>

namespace logpulse {

constexpr int         MAX_WORKERS = 16;
constexpr int         RANK_CAP    = 32;    // entradas por ranking que publica cada trabajador
constexpr std::size_t KEY_LEN     = 128;   // IPs y URLs mas largas se truncan

enum WorkerState : int32_t { W_IDLE = 0, W_RUNNING, W_DONE, W_ERROR, W_DEAD };
enum MsgType     : int32_t { MSG_START = 1, MSG_END, MSG_ERROR };

struct ShmRankCount { char key[KEY_LEN]; uint64_t count; };
struct ShmRankAvg   { char url[KEY_LEN];  uint64_t timed_hits; double avg_time; };

// Un "slot" por trabajador. Solo el trabajador escribe en su slot (bajo `lock`);
// el coordinador solo lee.
struct WorkerSlot {
    sem_t    lock;                 // semaforo POSIX con pshared = 1
    int32_t  state;                // WorkerState
    pid_t    pid;
    char     file[256];
    uint64_t version;              // sube con cada publicacion
    uint64_t lines_read, total_requests, malformed_lines, total_bytes;
    uint64_t status[5];            // 2xx 3xx 4xx 5xx otros
    double   elapsed_seconds;
    int32_t  n_ips, n_urls, n_slow;
    ShmRankCount top_ips[RANK_CAP];
    ShmRankCount top_urls[RANK_CAP];
    ShmRankAvg   slowest[RANK_CAP];
};

struct SharedRegion {
    int32_t    n_workers;
    WorkerSlot w[MAX_WORKERS];
};

// Mensaje por la tuberia de estado. sizeof << PIPE_BUF => cada write() es atomico,
// asi que varios trabajadores pueden escribir en la misma tuberia sin mezclarse.
struct StatusMsg {
    int32_t worker_id;
    int32_t type;                  // MsgType
    pid_t   pid;
    char    text[64];
};

}  // namespace logpulse
