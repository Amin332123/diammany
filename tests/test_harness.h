#pragma once
// Tiny test harness, no external dependencies.
//
// CHECK records a failure and keeps going (good for value comparisons).
// ASSERT is for preconditions the next lines dereference or index into:
// if it fails, continuing would crash and hide the real failure, so it
// prints and aborts the suite. Use ASSERT before any pointer dereference
// or unchecked indexing that depends on the condition.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace test {
inline int& failures() { static int f = 0; return f; }
inline int& checks() { static int c = 0; return c; }
inline std::string& current() { static std::string s; return s; }

inline void begin(const char* name) {
    current() = name;
    std::printf("[test] %s\n", name);
}
inline void check(bool cond, const char* expr, const char* file, int line) {
    ++checks();
    if (!cond) {
        ++failures();
        std::printf("  FAIL %s (%s:%d): %s\n", current().c_str(), file, line, expr);
    }
}
inline void assert_check(bool cond, const char* expr, const char* file, int line) {
    ++checks();
    if (!cond) {
        ++failures();
        std::printf("  ASSERT FAILED %s (%s:%d): %s\n", current().c_str(), file, line, expr);
        std::printf("  Aborting: later lines depend on this precondition.\n");
        std::fflush(stdout);
        std::abort();
    }
}
inline void near(double a, double b, double tol, const char* expr,
                 const char* file, int line) {
    ++checks();
    if (!(std::fabs(a - b) <= tol)) { // NaN fails here, as it should
        ++failures();
        std::printf("  FAIL %s (%s:%d): %s (got %.8g want %.8g tol %g)\n",
                    current().c_str(), file, line, expr, a, b, tol);
    }
}
inline int summary() {
    std::printf("\n%d checks, %d failures\n", checks(), failures());
    return failures() == 0 ? 0 : 1;
}
} // namespace test

#define BEGIN(name) test::begin(name)
#define CHECK(cond) test::check((cond), #cond, __FILE__, __LINE__)
#define ASSERT(cond) test::assert_check((cond), #cond, __FILE__, __LINE__)
// Arguments are evaluated exactly once (passed by value to near()).
#define CHECK_NEAR(a, b, tol) \
    test::near((a), (b), (tol), #a " ~= " #b, __FILE__, __LINE__)
