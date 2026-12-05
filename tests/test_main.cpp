// Runs all registered test cases, or only those of the suite named in argv[1].
// Exit codes: 0 pass, 1 failure, 77 every selected case skipped (CTest SKIP).
#include <cstring>

#include "thd_test.hpp"

int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : nullptr;
    int run = 0, failed = 0, skipped = 0;
    for (const auto& c : thdtest::registry()) {
        if (only && std::strcmp(only, c.suite) != 0)
            continue;
        thdtest::ctx() = {};
        std::printf("[ RUN  ] %s.%s\n", c.suite, c.name);
        try {
            c.fn();
        } catch (const thdtest::SkipException&) {
        }
        ++run;
        if (thdtest::ctx().failures) {
            ++failed;
            std::printf("[ FAIL ] %s.%s (%d)\n", c.suite, c.name, thdtest::ctx().failures);
        } else if (thdtest::ctx().skipped) {
            ++skipped;
            std::printf("[ SKIP ] %s.%s: %s\n", c.suite, c.name, thdtest::ctx().skip_reason.c_str());
        } else {
            std::printf("[  OK  ] %s.%s\n", c.suite, c.name);
        }
    }
    std::printf("%d run, %d failed, %d skipped\n", run, failed, skipped);
    if (run == 0)
        return 1;
    if (failed)
        return 1;
    return (skipped == run) ? 77 : 0;
}
