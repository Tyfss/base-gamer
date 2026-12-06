#pragma once
#include <windows.h>
#include <cstdint>

namespace bg {

// Relógio de alta precisão do Windows (QueryPerformanceCounter) em microssegundos.
inline int64_t qpcFrequency() {
    static int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return (int64_t)f.QuadPart;
    }();
    return freq;
}

inline uint64_t qpcToUs(int64_t qpc) {
    int64_t f = qpcFrequency();
    return (uint64_t)((qpc / f) * 1000000 + (qpc % f) * 1000000 / f);
}

inline uint64_t nowUs() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return qpcToUs(c.QuadPart);
}

}  // namespace bg
