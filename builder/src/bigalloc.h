// Allocator for large byte/POD buffers whose resize() leaves new elements uninitialized instead of
// zeroing them first (every user overwrites what it resizes).
#pragma once
#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>
#include <vector>

namespace cnxt {

template <class T>
struct BigAlloc {
    using value_type = T;
    BigAlloc() = default;
    template <class U> BigAlloc(const BigAlloc<U>&) {}
    T* allocate(size_t n) { return (T*)::operator new(n * sizeof(T)); }
    void deallocate(T* p, size_t) { ::operator delete(p); }
    template <class U> void construct(U* p) noexcept { ::new ((void*)p) U; }
    template <class U, class... A> void construct(U* p, A&&... a) { ::new ((void*)p) U(std::forward<A>(a)...); }
    template <class U> bool operator==(const BigAlloc<U>&) const { return true; }
    template <class U> bool operator!=(const BigAlloc<U>&) const { return false; }
};

using Bytes = std::vector<uint8_t, BigAlloc<uint8_t>>;
template <class T> using BigVec = std::vector<T, BigAlloc<T>>;

} // namespace cnxt
