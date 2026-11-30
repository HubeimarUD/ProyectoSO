#include "reader.h"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace logpulse {

namespace {

constexpr std::size_t READ_CHUNK   = 64 * 1024;
constexpr int         LIVE_WAIT_MS = 250;   // tope de la espera en poll(); de paso se revisa la rotacion
// Tras una rotacion el escritor puede seguir un rato sobre el archivo renombrado (logrotate renombra
// primero y avisa despues). Solo se cambia al archivo nuevo cuando el viejo lleva este tiempo sin crecer.
constexpr auto        ROTATE_GRACE = std::chrono::milliseconds(1000);

ssize_t read_retry(int fd, void* p, std::size_t n) {
    ssize_t r;
    while ((r = read(fd, p, n)) == -1 && errno == EINTR) {}
    return r;
}

// Saca la primera linea completa de buf a partir de pos.
// Con fin == true entrega tambien el resto que quedo sin '\n'.
bool pop_line(std::string& buf, std::size_t& pos, bool fin, std::string& out) {
    if (pos >= buf.size()) {
        buf.clear();
        pos = 0;
        return false;
    }
    std::size_t nl = buf.find('\n', pos);
    if (nl == std::string::npos) {
        if (!fin) return false;
        out.assign(buf, pos, std::string::npos);
        buf.clear();
        pos = 0;
        return true;
    }
    out.assign(buf, pos, nl - pos);
    pos = nl + 1;
    if (pos >= buf.size()) {
        buf.clear();
        pos = 0;
    }
    return true;
}

// Lee de fd y agrega al final de buf (descartando antes lo ya entregado).
// Devuelve lo leido; 0 en fin de archivo o si no hay nada nuevo todavia.
std::size_t append_chunk(int fd, std::string& buf, std::size_t& pos) {
    if (pos > 0) {
        buf.erase(0, pos);
        pos = 0;
    }
    std::size_t old = buf.size();
    buf.resize(old + READ_CHUNK);
    ssize_t r = read_retry(fd, &buf[old], READ_CHUNK);
    if (r <= 0) {
        buf.resize(old);
        return 0;
    }
    buf.resize(old + static_cast<std::size_t>(r));
    return static_cast<std::size_t>(r);
}

}  // namespace

const char* source_name(Source s) {
    switch (s) {
        case Source::Read: return "read";
        case Source::Mmap: return "mmap";
        case Source::Live: return "vivo";
    }
    return "?";
}

bool parse_source(const std::string& s, Source& out) {
    if (s == "read") { out = Source::Read; return true; }
    if (s == "mmap") { out = Source::Mmap; return true; }
    return false;
}

// ReadSource

ReadSource::~ReadSource() {
    if (fd_ >= 0) close(fd_);
}

bool ReadSource::open() {
    fd_ = ::open(path_.c_str(), O_RDONLY);
    return fd_ >= 0;
}

bool ReadSource::next_line(std::string& out) {
    for (;;) {
        if (pop_line(buf_, pos_, eof_, out)) return true;
        if (eof_ || stopped()) return false;
        if (append_chunk(fd_, buf_, pos_) == 0) eof_ = true;
    }
}

// MmapSource

MmapSource::~MmapSource() {
    if (base_ != nullptr) munmap(const_cast<char*>(base_), size_);
}

bool MmapSource::open() {
    int fd = ::open(path_.c_str(), O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return false; }
    size_ = static_cast<std::size_t>(st.st_size);
    if (size_ == 0) { close(fd); return true; }     // archivo vacio: no hay nada que mapear

    void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);                                       // el mapa sigue valido sin el descriptor
    if (p == MAP_FAILED) { size_ = 0; return false; }
    madvise(p, size_, MADV_SEQUENTIAL);
    base_ = static_cast<const char*>(p);
    return true;
}

bool MmapSource::next_line(std::string& out) {
    if (pos_ >= size_ || stopped()) return false;
    const char* start = base_ + pos_;
    const char* end   = static_cast<const char*>(std::memchr(start, '\n', size_ - pos_));
    if (end == nullptr) {
        out.assign(start, size_ - pos_);
        pos_ = size_;
    } else {
        out.assign(start, static_cast<std::size_t>(end - start));
        pos_ = static_cast<std::size_t>(end - base_) + 1;
    }
    return true;
}

// LiveSource

LiveSource::~LiveSource() {
    close_file();
    if (inotify_fd_ >= 0) close(inotify_fd_);
}

bool LiveSource::open() {
    std::size_t slash = path_.rfind('/');
    if (slash == std::string::npos) {
        dir_  = ".";
        name_ = path_;
    } else {
        dir_  = (slash == 0) ? "/" : path_.substr(0, slash);
        name_ = path_.substr(slash + 1);
    }

    inotify_fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd_ < 0) return false;
    // Se vigila el directorio y no el archivo: asi tambien se ve cuando lo renombran o lo crean de nuevo.
    watch_ = inotify_add_watch(inotify_fd_, dir_.c_str(),
                               IN_MODIFY | IN_CREATE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE);
    if (watch_ < 0) return false;

    open_file();          // puede no existir todavia; se abre cuando aparezca
    return true;
}

bool LiveSource::open_file() {
    int fd = ::open(path_.c_str(), O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return false; }
    fd_    = fd;
    inode_ = st.st_ino;
    dev_   = st.st_dev;
    last_data_ = std::chrono::steady_clock::now();
    return true;
}

void LiveSource::close_file() {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
}

bool LiveSource::read_available() {
    if (fd_ < 0) return false;
    bool any = false;
    for (;;) {
        std::size_t n = append_chunk(fd_, buf_, pos_);
        if (n == 0) return any;
        any = true;
        if (n < READ_CHUNK) return true;
    }
}

bool LiveSource::rotated() const {
    if (fd_ < 0) return false;
    struct stat st;
    if (stat(path_.c_str(), &st) < 0) return true;        // lo renombraron o lo borraron
    return st.st_ino != inode_ || st.st_dev != dev_;      // el nombre ya es otro archivo
}

void LiveSource::wait_for_change() {
    struct pollfd pfd;
    pfd.fd      = inotify_fd_;
    pfd.events  = POLLIN;
    pfd.revents = 0;
    int r = poll(&pfd, 1, LIVE_WAIT_MS);
    if (r <= 0) return;

    // Los eventos solo despiertan al lector: que paso realmente se decide con read() y stat().
    alignas(struct inotify_event) char ev[4096];
    while (read(inotify_fd_, ev, sizeof(ev)) > 0) {}
}

bool LiveSource::next_line(std::string& out) {
    for (;;) {
        if (pop_line(buf_, pos_, false, out)) return true;
        if (stopped()) {
            // Al parar se entrega lo que quedo sin '\n' para no perder la ultima linea.
            return pop_line(buf_, pos_, true, out);
        }

        if (fd_ < 0 && !open_file()) {
            wait_for_change();
            continue;
        }

        if (read_available()) {
            last_data_ = std::chrono::steady_clock::now();
            continue;
        }

        if (rotated() && std::chrono::steady_clock::now() - last_data_ >= ROTATE_GRACE) {
            // Rotacion: el archivo viejo ya no crece y se leyo hasta el final. Lo que quedo sin '\n'
            // se entrega como linea y el archivo nuevo se empieza desde cero.
            close_file();
            if (pop_line(buf_, pos_, true, out)) return true;
            continue;
        }

        wait_for_change();
    }
}

}  // namespace logpulse
