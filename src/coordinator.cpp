#include "coordinator.h"

#include "pipeline.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <unordered_map>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace logpulse {

volatile sig_atomic_t g_sigchld    = 0;
volatile sig_atomic_t g_terminate  = 0;

static void on_sigchld(int) { g_sigchld = 1; }
static void on_term(int)    { g_terminate = 1; }

void install_signal_handlers() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);

    sa.sa_handler = on_sigchld;
    sa.sa_flags   = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, nullptr);

    sa.sa_handler = on_term;
    sa.sa_flags   = 0;               // sin SA_RESTART: que interrumpa las esperas
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
}

namespace {

void copy_key(char* dst, const std::string& src) {
    std::snprintf(dst, KEY_LEN, "%s", src.c_str());   // trunca y siempre termina en '\0'
}

void sem_wait_retry(sem_t* s) {
    while (sem_wait(s) == -1 && errno == EINTR) {}
}

}  

//  coordinador

bool Coordinator::start(const std::vector<std::string>& files, int parsers, Source src) {
    const int n = static_cast<int>(files.size());
    if (n < 1 || n > MAX_WORKERS) return false;

    // 1) Segmento de memoria compartida
    shm_name_ = "/logpulse_" + std::to_string(getpid());
    int fd = shm_open(shm_name_.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) { std::perror("shm_open"); return false; }
    if (ftruncate(fd, sizeof(SharedRegion)) < 0) {
        std::perror("ftruncate"); close(fd); shm_unlink(shm_name_.c_str()); return false;
    }
    void* p = mmap(nullptr, sizeof(SharedRegion), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        std::perror("mmap"); shm_unlink(shm_name_.c_str()); return false;
    }
    shm_ = static_cast<SharedRegion*>(p);
    std::memset(shm_, 0, sizeof(SharedRegion));
    shm_->n_workers = n;
    for (int i = 0; i < n; ++i) {
        sem_init(&shm_->w[i].lock, /*pshared=*/1, /*valor=*/1);
        std::snprintf(shm_->w[i].file, sizeof(shm_->w[i].file), "%s", files[i].c_str());
        shm_->w[i].state = W_RUNNING;     // ANTES del fork: el hijo puede terminar muy rapido
    }

    // 2) Tuberia de estado (trabajadores escriben, coordinador lee)
    int fds[2];
    if (pipe(fds) < 0) { std::perror("pipe"); shutdown(); return false; }
    pipe_r_ = fds[0];
    pipe_w_ = fds[1];
    fcntl(pipe_r_, F_SETFL, fcntl(pipe_r_, F_GETFL) | O_NONBLOCK);

    install_signal_handlers();

    // 3) Un proceso por archivo. Aun no hay hilos en este proceso: fork() es seguro.
    pids_.assign(static_cast<std::size_t>(n), -1);
    alive_.assign(static_cast<std::size_t>(n), false);
    for (int i = 0; i < n; ++i) {
        pid_t pid = fork();
        if (pid < 0) { std::perror("fork"); shutdown(); return false; }
        if (pid == 0) {
            worker_main(i, files[static_cast<std::size_t>(i)], parsers, src);   // no retorna
        }
        pids_[static_cast<std::size_t>(i)]  = pid;
        alive_[static_cast<std::size_t>(i)] = true;
        shm_->w[i].pid = pid;
    }
    close(pipe_w_);      // el padre solo lee; asi el hijo cierra el extremo y aparece EOF
    pipe_w_ = -1;
    return true;
}

// trabajador

void Coordinator::worker_main(int id, const std::string& file, int parsers, Source src) {
    // Heredamos los manejadores del padre: restaurarlos.
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = SIG_IGN;                  // Ctrl+C lo atiende el coordinador, no el hijo
    sigaction(SIGINT, &sa, nullptr);
    g_terminate   = 0;
    sa.sa_handler = on_term;                  // SIGTERM: el lector para, se unen los hilos y se publica lo ultimo
    sigaction(SIGTERM, &sa, nullptr);
    sa.sa_handler = SIG_DFL;
    sigaction(SIGCHLD, &sa, nullptr);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);

    close(pipe_r_);

    auto send = [&](MsgType t, const char* txt) {
        StatusMsg m;
        std::memset(&m, 0, sizeof(m));
        m.worker_id = id;
        m.type      = t;
        m.pid       = getpid();
        std::snprintf(m.text, sizeof(m.text), "%s", txt);
        ssize_t r = write(pipe_w_, &m, sizeof(m));
        (void)r;
    };

    send(MSG_START, "inicio");

    std::unique_ptr<LineSource> source;
    switch (src) {
        case Source::Mmap: source = std::make_unique<MmapSource>(file, &g_terminate); break;
        case Source::Live: source = std::make_unique<LiveSource>(file, &g_terminate); break;
        default:           source = std::make_unique<ReadSource>(file, &g_terminate); break;
    }

    // Cada segundo el hilo publicador del pipeline deja las metricas parciales en la shm.
    PipelineResult res;
    auto publish = [this, id](const MetricsSnapshot& parcial, uint64_t lines) {
        publish_slot(id, parcial, lines, W_RUNNING);
    };
    if (!run_pipeline(*source, parsers, res, publish)) {
        send(MSG_ERROR, "no se pudo abrir el archivo");
        _exit(1);
    }

    publish_slot(id, res.collector.snapshot(res.elapsed_seconds, RANK_CAP), res.lines_read, W_DONE);

    send(MSG_END, "fin");
    _exit(0);   // _exit: no ejecutar destructores ni atexit del padre duplicados
}

void Coordinator::publish_slot(int id, const MetricsSnapshot& snap, uint64_t lines, int32_t state) {
    WorkerSlot& s = shm_->w[id];
    sem_wait_retry(&s.lock);
    s.lines_read       = lines;
    s.total_requests   = snap.total_requests;
    s.malformed_lines  = snap.malformed_lines;
    s.total_bytes      = snap.total_bytes;
    s.status[0] = snap.status_2xx;
    s.status[1] = snap.status_3xx;
    s.status[2] = snap.status_4xx;
    s.status[3] = snap.status_5xx;
    s.status[4] = snap.status_other;
    s.elapsed_seconds  = snap.elapsed_seconds;

    s.n_ips = static_cast<int32_t>(snap.top_ips.size());
    for (int i = 0; i < s.n_ips; ++i) {
        copy_key(s.top_ips[i].key, snap.top_ips[static_cast<std::size_t>(i)].key);
        s.top_ips[i].count = snap.top_ips[static_cast<std::size_t>(i)].count;
    }
    s.n_urls = static_cast<int32_t>(snap.top_urls.size());
    for (int i = 0; i < s.n_urls; ++i) {
        copy_key(s.top_urls[i].key, snap.top_urls[static_cast<std::size_t>(i)].key);
        s.top_urls[i].count = snap.top_urls[static_cast<std::size_t>(i)].count;
    }
    s.n_slow = static_cast<int32_t>(snap.slowest_urls.size());
    for (int i = 0; i < s.n_slow; ++i) {
        const auto& r = snap.slowest_urls[static_cast<std::size_t>(i)];
        copy_key(s.slowest[i].url, r.url);
        s.slowest[i].timed_hits = r.timed_count;
        s.slowest[i].avg_time   = r.avg_time;
    }
    s.state = state;
    ++s.version;
    sem_post(&s.lock);
}

// eventos y senales

void Coordinator::drain_pipe() {
    if (pipe_r_ < 0) return;
    StatusMsg m;
    for (;;) {
        ssize_t r = read(pipe_r_, &m, sizeof(m));
        if (r == static_cast<ssize_t>(sizeof(m))) {
            char buf[160];
            const char* tipo = (m.type == MSG_START) ? "inicio"
                             : (m.type == MSG_END)   ? "fin" : "ERROR";
            std::snprintf(buf, sizeof(buf), "[trabajador %d | pid %d] %s: %s",
                          m.worker_id, static_cast<int>(m.pid), tipo, m.text);
            note(buf);
            if (m.type == MSG_ERROR && m.worker_id >= 0 && m.worker_id < n_workers())
                shm_->w[m.worker_id].state = W_ERROR;
        } else if (r == 0) {
            pipe_eof_ = true;      // todos los escritores cerraron
            return;
        } else {
            return;                // EAGAIN (vacia) o EINTR
        }
    }
}

void Coordinator::reap_children() {
    int st = 0;
    pid_t p;
    while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
        int idx = -1;
        for (std::size_t i = 0; i < pids_.size(); ++i)
            if (pids_[i] == p) { idx = static_cast<int>(i); break; }
        if (idx < 0) continue;
        alive_[static_cast<std::size_t>(idx)] = false;

        WorkerSlot& s = shm_->w[idx];
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && s.state == W_DONE) continue;   // fin normal

        char buf[160];
        if (WIFSIGNALED(st)) {
            std::snprintf(buf, sizeof(buf), "[trabajador %d | pid %d] MURIO por senal %d (%s)",
                          idx, static_cast<int>(p), WTERMSIG(st), strsignal(WTERMSIG(st)));
        } else {
            std::snprintf(buf, sizeof(buf), "[trabajador %d | pid %d] termino con codigo %d",
                          idx, static_cast<int>(p), WEXITSTATUS(st));
        }
        note(buf);
        if (s.state != W_ERROR) s.state = W_DEAD;
    }
}

void Coordinator::wait_events(int timeout_ms) {
    // Bloqueamos las senales y las desbloqueamos atomicamente dentro de ppoll(): asi no se pierde ningun SIGCHLD/SIGINT entre la comprobacion y la espera.
    sigset_t block, orig;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigprocmask(SIG_BLOCK, &block, &orig);

    if (!g_sigchld && !g_terminate) {
        struct pollfd pfd;
        pfd.fd      = pipe_eof_ ? -1 : pipe_r_;   // fd negativo: poll lo ignora
        pfd.events  = POLLIN;
        pfd.revents = 0;
        struct timespec ts;
        ts.tv_sec  = timeout_ms / 1000;
        ts.tv_nsec = static_cast<long>(timeout_ms % 1000) * 1000000L;
        int r = ppoll(&pfd, 1, &ts, &orig);
        if (r > 0) drain_pipe();
    }
    sigprocmask(SIG_SETMASK, &orig, nullptr);

    g_sigchld = 0;
    drain_pipe();
    reap_children();       // barato (WNOHANG); cubre cualquier SIGCHLD agrupado
}

bool Coordinator::all_finished() const {
    for (int i = 0; i < n_workers(); ++i)
        if (shm_->w[i].state == W_RUNNING) return false;
    return true;
}

bool Coordinator::run_until_done() {
    while (!g_terminate && !all_finished()) wait_events(200);
    drain_pipe();
    return !g_terminate;
}

std::vector<std::string> Coordinator::take_events() {
    std::vector<std::string> out;
    out.swap(events_);
    return out;
}

// lectura de shm

bool Coordinator::read_slot(int i, WorkerSlot& out) {
    if (!shm_ || i < 0 || i >= n_workers()) return false;
    WorkerSlot& s = shm_->w[i];

    // sem_timedwait: si un trabajador muere con el semaforo tomado (kill -9), el coordinador no se queda bloqueado para siempre.
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 100 * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }

    bool locked = false;
    while (true) {
        if (sem_timedwait(&s.lock, &ts) == 0) { locked = true; break; }
        if (errno != EINTR) break;
    }
    if (!locked && s.state != W_DEAD) return false;   // vivo pero ocupado: reintentar luego

    std::memcpy(&out, &s, sizeof(out));
    if (locked) sem_post(&s.lock);
    return true;
}

GlobalView Coordinator::aggregate(std::size_t top_n) {
    GlobalView g;
    std::unordered_map<std::string, uint64_t> ips, urls;
    std::map<std::string, std::pair<uint64_t, double>> slow;   // url -> (n, suma de tiempos)

    for (int i = 0; i < n_workers(); ++i) {
        WorkerSlot w;
        if (!read_slot(i, w)) continue;
        g.lines_read      += w.lines_read;
        g.total_requests  += w.total_requests;
        g.malformed_lines += w.malformed_lines;
        g.total_bytes     += w.total_bytes;
        for (int k = 0; k < 5; ++k) g.status[k] += w.status[k];
        g.elapsed_seconds = std::max(g.elapsed_seconds, w.elapsed_seconds);   // corren en paralelo

        for (int k = 0; k < w.n_ips;  ++k) ips[w.top_ips[k].key]   += w.top_ips[k].count;
        for (int k = 0; k < w.n_urls; ++k) urls[w.top_urls[k].key] += w.top_urls[k].count;
        for (int k = 0; k < w.n_slow; ++k) {
            auto& e = slow[w.slowest[k].url];
            e.first  += w.slowest[k].timed_hits;
            e.second += w.slowest[k].avg_time * static_cast<double>(w.slowest[k].timed_hits);
        }
    }
    g.requests_per_second =
        (g.elapsed_seconds > 0.0) ? static_cast<double>(g.total_requests) / g.elapsed_seconds : 0.0;

    auto by_count = [](const std::pair<std::string, uint64_t>& a, const std::pair<std::string, uint64_t>& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    };
    g.top_ips.assign(ips.begin(), ips.end());
    std::sort(g.top_ips.begin(), g.top_ips.end(), by_count);
    if (g.top_ips.size() > top_n) g.top_ips.resize(top_n);
    g.top_urls.assign(urls.begin(), urls.end());
    std::sort(g.top_urls.begin(), g.top_urls.end(), by_count);
    if (g.top_urls.size() > top_n) g.top_urls.resize(top_n);

    for (const auto& [u, e] : slow)
        if (e.first > 0) g.slowest_urls.emplace_back(u, e.second / static_cast<double>(e.first));
    std::sort(g.slowest_urls.begin(), g.slowest_urls.end(),
              [](const std::pair<std::string, double>& a, const std::pair<std::string, double>& b) {
                  if (a.second != b.second) return a.second > b.second;
                  return a.first < b.first;
              });
    if (g.slowest_urls.size() > top_n) g.slowest_urls.resize(top_n);
    return g;
}

// cierre

void Coordinator::stop_workers() {
    for (std::size_t i = 0; i < pids_.size(); ++i)
        if (alive_[i]) kill(pids_[i], SIGTERM);
    for (std::size_t i = 0; i < pids_.size(); ++i) {
        if (!alive_[i]) continue;
        int st;
        while (waitpid(pids_[i], &st, 0) == -1 && errno == EINTR) {}
        alive_[i] = false;
    }
    drain_pipe();
}

void Coordinator::shutdown() {
    if (!shm_) return;

    stop_workers();

    if (pipe_r_ >= 0) { close(pipe_r_); pipe_r_ = -1; }
    if (pipe_w_ >= 0) { close(pipe_w_); pipe_w_ = -1; }

    for (int i = 0; i < shm_->n_workers; ++i) sem_destroy(&shm_->w[i].lock);
    munmap(shm_, sizeof(SharedRegion));
    shm_ = nullptr;
    shm_unlink(shm_name_.c_str());
}

}  // namespace logpulse
