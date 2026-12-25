#pragma once

#include <cstdio>

namespace testutil {

inline int& Failures() {
    static int failures = 0;
    return failures;
}

inline void ReportFailure(const char* file, int line, const char* expr) {
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expr);
    ++Failures();
}

inline int Finish() {
    if (Failures() == 0) {
        std::printf("all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d check(s) failed\n", Failures());
    return 1;
}

} // namespace testutil

#define CHECK(expr)                                                              \
    do {                                                                         \
        if (!(expr)) {                                                           \
            ::testutil::ReportFailure(__FILE__, __LINE__, #expr);                \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        if (!((a) == (b))) {                                                     \
            ::testutil::ReportFailure(__FILE__, __LINE__, #a " == " #b);         \
        }                                                                        \
    } while (0)
