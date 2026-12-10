// arena.h - bump allocator over caller-owned memory.
//
// All core objects take their storage from an Arena during init() and never
// allocate afterwards. On the desktop the arena wraps a std::vector; on bare
// metal it wraps a static buffer or a region carved from the linker map.
#pragma once
#include <cstddef>
#include <cstdint>

namespace kc {

class Arena {
public:
    Arena() = default;
    Arena(void* base, std::size_t bytes) { reset(base, bytes); }

    void reset(void* base, std::size_t bytes) {
        base_ = static_cast<std::uint8_t*>(base);
        size_ = bytes;
        used_ = 0;
        failed_ = false;
    }

    // Returns nullptr (and sets failed()) when the arena is exhausted.
    template <typename T>
    T* alloc(std::size_t count, std::size_t align = 64) {
        std::uintptr_t p = reinterpret_cast<std::uintptr_t>(base_) + used_;
        std::uintptr_t aligned = (p + (align - 1)) & ~(std::uintptr_t)(align - 1);
        std::size_t need = (aligned - p) + count * sizeof(T);
        if (failed_ || used_ + need > size_) {
            failed_ = true;
            return nullptr;
        }
        used_ += need;
        T* out = reinterpret_cast<T*>(aligned);
        for (std::size_t i = 0; i < count; ++i) out[i] = T();
        return out;
    }

    std::size_t used() const { return used_; }
    std::size_t capacity() const { return size_; }
    bool failed() const { return failed_; }

private:
    std::uint8_t* base_ = nullptr;
    std::size_t size_ = 0;
    std::size_t used_ = 0;
    bool failed_ = false;
};

}  // namespace kc
