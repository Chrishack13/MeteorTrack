#pragma once

#include <cstddef>
#include <cstdlib>
#include <malloc.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

inline void *volk_malloc(size_t size, size_t alignment)
{
    using fn_t = void *(*)(size_t, size_t);
    static fn_t fn = []() -> fn_t {
        HMODULE h = GetModuleHandleA("volk.dll");
        if (!h) h = LoadLibraryA("volk.dll");
        if (!h) return nullptr;
        auto p = reinterpret_cast<fn_t>(GetProcAddress(h, "?volk_malloc@@YAPEAX_K0@Z"));
        if (!p) p = reinterpret_cast<fn_t>(GetProcAddress(h, "volk_malloc"));
        return p;
    }();
    if (fn)
        return fn(size, alignment);
    return _aligned_malloc(size, alignment > 16 ? alignment : 32);
}

inline void volk_free(void *aptr)
{
    using fn_t = void (*)(void *);
    static fn_t fn = []() -> fn_t {
        HMODULE h = GetModuleHandleA("volk.dll");
        if (!h) h = LoadLibraryA("volk.dll");
        if (!h) return nullptr;
        auto p = reinterpret_cast<fn_t>(GetProcAddress(h, "?volk_free@@YAXPEAX@Z"));
        if (!p) p = reinterpret_cast<fn_t>(GetProcAddress(h, "volk_free"));
        return p;
    }();
    if (fn)
        fn(aptr);
    else
        _aligned_free(aptr);
}

inline size_t volk_get_alignment(void)
{
    using fn_t = size_t (*)(void);
    static fn_t fn = []() -> fn_t {
        HMODULE h = GetModuleHandleA("volk.dll");
        if (!h) h = LoadLibraryA("volk.dll");
        if (!h) return nullptr;
        auto p = reinterpret_cast<fn_t>(GetProcAddress(h, "?volk_get_alignment@@YA_KXZ"));
        if (!p) p = reinterpret_cast<fn_t>(GetProcAddress(h, "volk_get_alignment"));
        return p;
    }();
    if (fn)
        return fn();
    return 32;
}
#endif
