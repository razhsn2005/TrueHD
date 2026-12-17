#pragma once

#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>
#include <utility>

namespace thdtest {

inline int decode_exit(std::string_view file) {
    return file == "truehd_5.1.raw" || file == "ticket-1726-monocut.thd" ||
           file == "spdifenc-branch-padding.thd" ? 10 : 0;
}

// Own only a directory we created atomically. Never reuse a previous run.
class ScratchDir {
public:
    std::filesystem::path path;
    ScratchDir() {
        std::error_code ec;
        const auto root = std::filesystem::temp_directory_path(ec);
        if (ec)
            return;
        std::random_device rng;
        for (int i = 0; i < 10; ++i) {
            auto candidate = root / ("thd-test-" + std::to_string(rng()));
            if (std::filesystem::create_directory(candidate, ec)) {
                path = std::move(candidate);
                break;
            }
        }
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    ~ScratchDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
            if (ec)
                std::fprintf(stderr, "Failed to clean test directory: %s\n", ec.message().c_str());
        }
    }
};
} // namespace thdtest
