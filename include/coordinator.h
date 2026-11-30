#pragma once
#include "ipc.h"
#include "metrics.h"
#include "reader.h"

#include <csignal>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace logpulse {

extern volatile sig_atomic_t g_sigchld;
extern volatile sig_atomic_t g_terminate;
void install_signal_handlers();   // sigaction: SIGINT, SIGTERM, SIGCHLD


struct GlobalView {
    uint64_t lines_read = 0, total_requests = 0, malformed_lines = 0, total_bytes = 0;
    uint64_t status[5] = {0, 0, 0, 0, 0};
    double   elapsed_seconds = 0.0, requests_per_second = 0.0;
    std::vector<std::pair<std::string, uint64_t>> top_ips, top_urls;
    std::vector<std::pair<std::string, double>>   slowest_urls;
};

class Coordinator {
public:
    ~Coordinator() { shutdown(); }

    // Crea shm + semaforos + tuberia y lanza un proceso trabajador por archivo.
    // `src` dice como lee cada trabajador: read(), mmap() o modo vivo con inotify.
    bool start(const std::vector<std::string>& files, int parsers, Source src = Source::Read);

    // Espera (sin espera activa) hasta que todos terminen o llegue SIGINT/SIGTERM. devuelve false si fue interrumpido por senal.
    bool run_until_done();

    // Una iteracion del bucle de eventos: tuberia + SIGCHLD. Sirve tambien para el hilo de estado de la UI.
    void wait_events(int timeout_ms);

    int  n_workers() const { return shm_ ? shm_->n_workers : 0; }
    bool read_slot(int i, WorkerSlot& out);              // copia consistente de un slot
    GlobalView aggregate(std::size_t top_n = 10);
    std::vector<std::string> take_events();              // mensajes para el panel
    bool all_finished() const;                           // ningun trabajador sigue en W_RUNNING

    void stop_workers();                                 // SIGTERM a los vivos y waitpid; la shm sigue legible
    void shutdown();                                     // idempotente

private:
    SharedRegion*            shm_ = nullptr;
    std::string              shm_name_;
    int                      pipe_r_ = -1, pipe_w_ = -1;
    bool                     pipe_eof_ = false;
    std::vector<pid_t>       pids_;
    std::vector<bool>        alive_;
    std::vector<std::string> events_;

    void worker_main(int id, const std::string& file, int parsers, Source src);   // corre en el hijo
    void publish_slot(int id, const MetricsSnapshot& snap, uint64_t lines, int32_t state);
    void drain_pipe();
    void reap_children();
    void note(const std::string& s) { events_.push_back(s); }
};

}  
