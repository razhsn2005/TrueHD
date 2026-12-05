// thd_test.hpp - minimal self-contained test harness (no third-party code).
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace thdtest {

struct Case {
    const char* suite;
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}

struct Ctx {
    int failures = 0;
    bool skipped = false;
    std::string skip_reason;
};
inline Ctx& ctx() {
    static Ctx c;
    return c;
}

struct Registrar {
    Registrar(const char* s, const char* n, std::function<void()> f) {
        registry().push_back({s, n, std::move(f)});
    }
};

struct SkipException {};

} // namespace thdtest

#define THD_CAT2(a, b) a##b
#define THD_CAT(a, b) THD_CAT2(a, b)
#define TEST_CASE(suite, name)                                                         \
    static void THD_CAT(test_fn_, __LINE__)();                                         \
    static thdtest::Registrar THD_CAT(test_reg_, __LINE__)(suite, name,                \
                                                           THD_CAT(test_fn_, __LINE__)); \
    static void THD_CAT(test_fn_, __LINE__)()

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            ++thdtest::ctx().failures;                                                 \
            std::fprintf(stderr, "  CHECK failed: %s  (%s:%d)\n", #cond, __FILE__, __LINE__); \
        }                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                 \
    do {                                                                               \
        const auto thd_a_ = (a);                                                       \
        const auto thd_b_ = (b);                                                       \
        if (!(thd_a_ == thd_b_)) {                                                     \
            ++thdtest::ctx().failures;                                                 \
            std::fprintf(stderr, "  CHECK_EQ failed: %s == %s  [%lld vs %lld]  (%s:%d)\n", #a, #b, \
                         static_cast<long long>(thd_a_), static_cast<long long>(thd_b_),  \
                         __FILE__, __LINE__);                                          \
        }                                                                              \
    } while (0)

#define REQUIRE(cond)                                                                  \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            ++thdtest::ctx().failures;                                                 \
            std::fprintf(stderr, "  REQUIRE failed: %s  (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return;                                                                    \
        }                                                                              \
    } while (0)

#define SKIP(reason)                                                                   \
    do {                                                                               \
        thdtest::ctx().skipped = true;                                                 \
        thdtest::ctx().skip_reason = (reason);                                         \
        throw thdtest::SkipException{};                                                \
    } while (0)
