#pragma once

#include <volk/volk.h>
#include <vector>
#include <cstddef>
#include <new>

namespace volk
{
    template <class T>
    struct allocator
    {
        typedef T value_type;
        typedef T *pointer;
        typedef const T *const_pointer;
        typedef T &reference;
        typedef const T &const_reference;
        typedef std::size_t size_type;
        typedef std::ptrdiff_t difference_type;

        allocator() noexcept = default;
        template <class U>
        allocator(const allocator<U> &) noexcept {}

        T *allocate(std::size_t n)
        {
            if (n == 0)
                return nullptr;
            void *p = volk_malloc(n * sizeof(T), volk_get_alignment());
            if (!p)
                throw std::bad_alloc();
            return static_cast<T *>(p);
        }

        void deallocate(T *p, std::size_t) noexcept
        {
            volk_free(p);
        }

        template <class U>
        bool operator==(const allocator<U> &) const noexcept { return true; }
        template <class U>
        bool operator!=(const allocator<U> &) const noexcept { return false; }
    };

    template <typename T>
    using vector = std::vector<T, allocator<T>>;
}
