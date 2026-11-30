#pragma once
// Fuentes de lineas para el pipeline. Las tres entregan lineas completas, sin el '\n':
//   ReadSource  read() con bufer de 64 KB (modo lote, linea base de la medicion)
//   MmapSource  mmap() del archivo completo + madvise (modo lote)
//   LiveSource  inotify sobre el directorio, lee solo lo nuevo y sigue la rotacion (modo vivo)
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <string>

#include <sys/types.h>

namespace logpulse {

enum class Source { Read, Mmap, Live };

const char* source_name(Source s);
bool parse_source(const std::string& s, Source& out);   // "read" | "mmap"

class LineSource {
public:
    LineSource(const std::string& path, const volatile sig_atomic_t* stop)
        : path_(path), stop_(stop) {}
    virtual ~LineSource() = default;

    virtual bool open() = 0;
    // false cuando no hay mas lineas: fin de archivo, o parada pedida por senal.
    virtual bool next_line(std::string& out) = 0;

    const std::string& path() const { return path_; }

protected:
    bool stopped() const { return stop_ != nullptr && *stop_ != 0; }

    std::string path_;
    const volatile sig_atomic_t* stop_;
};

class ReadSource : public LineSource {
public:
    using LineSource::LineSource;
    ~ReadSource() override;
    bool open() override;
    bool next_line(std::string& out) override;

private:
    int         fd_  = -1;
    bool        eof_ = false;
    std::string buf_;
    std::size_t pos_ = 0;
};

class MmapSource : public LineSource {
public:
    using LineSource::LineSource;
    ~MmapSource() override;
    bool open() override;
    bool next_line(std::string& out) override;

private:
    const char* base_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_  = 0;
};

class LiveSource : public LineSource {
public:
    using LineSource::LineSource;
    ~LiveSource() override;
    bool open() override;
    bool next_line(std::string& out) override;

private:
    bool open_file();                // abre path_ y guarda su inodo
    void close_file();
    bool read_available();           // lee lo nuevo del fd actual; false si no habia nada
    bool rotated() const;            // el nombre apunta a otro inodo (o ya no existe)
    void wait_for_change();          // poll() sobre inotify, con tope de tiempo

    int         inotify_fd_ = -1;
    int         watch_      = -1;
    int         fd_         = -1;
    ino_t       inode_      = 0;
    dev_t       dev_        = 0;
    std::string dir_, name_;
    std::string buf_;                // bytes leidos y aun no entregados
    std::size_t pos_ = 0;
    std::chrono::steady_clock::time_point last_data_;   // ultima vez que el archivo actual tuvo bytes nuevos
};

}  // namespace logpulse
