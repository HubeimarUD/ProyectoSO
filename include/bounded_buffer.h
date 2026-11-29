#ifndef LOGPULSE_BOUNDED_BUFFER_H
#define LOGPULSE_BOUNDED_BUFFER_H

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <utility>
#include <vector>

namespace logpulse {

// Búfer circular acotado (productor-consumidor).
//  - push() se bloquea mientras el búfer está lleno  (cond not_full_)
//  - pop()  se bloquea mientras el búfer está vacío  (cond not_empty_)
// Sin espera activa y sin sleep(): solo mutex + variables de condición.
template <typename T>
class BoundedBuffer {
public:
    explicit BoundedBuffer(std::size_t capacity)
        : buf_(capacity > 0 ? capacity : 1), capacity_(capacity > 0 ? capacity : 1) {}

    BoundedBuffer(const BoundedBuffer&) = delete;
    BoundedBuffer& operator=(const BoundedBuffer&) = delete;

    void push(T item) {
        std::unique_lock<std::mutex> lk(mtx_);
        not_full_.wait(lk, [this] { return count_ < capacity_; });
        buf_[tail_] = std::move(item);
        tail_ = (tail_ + 1) % capacity_;
        ++count_;
        lk.unlock();
        not_empty_.notify_one();
    }

    T pop() {
        std::unique_lock<std::mutex> lk(mtx_);
        not_empty_.wait(lk, [this] { return count_ > 0; });
        T item = std::move(buf_[head_]);
        head_ = (head_ + 1) % capacity_;
        --count_;
        lk.unlock();
        not_full_.notify_one();
        return item;
    }

private:
    std::vector<T> buf_;
    const std::size_t capacity_;
    std::size_t head_ = 0;
    std::size_t tail_ = 0;
    std::size_t count_ = 0;

    std::mutex mtx_;
    std::condition_variable not_full_;
    std::condition_variable not_empty_;
};

} // namespace logpulse

#endif
