#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace archive
{
    struct zip_limits
    {
        unsigned entries = 32768;
        std::uint64_t file_bytes = 4ull * 1024 * 1024 * 1024;
        std::uint64_t total_bytes = 16ull * 1024 * 1024 * 1024;
        std::uint64_t reserve_bytes = 1024ull * 1024 * 1024;
        std::function<std::optional<std::uint64_t>(const std::filesystem::path&)> free_space;
    };

    // Creates a fresh staging directory, removes it on failure and returns the reason to the caller.
    std::string extract_zip(const std::filesystem::path& source, const std::filesystem::path& into,
                            const zip_limits& limits = {});
}
