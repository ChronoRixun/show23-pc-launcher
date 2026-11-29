#pragma once

#include "show23/input_paths.hpp"
#include <versions/records.hpp>

namespace launcher_move
{
    struct places;

    namespace trust
    {
        struct receipt
        {
            std::string version, entry_sha256, inventory_sha256;
            std::uint64_t entry_size{};
            bool operator==(const receipt&) const = default;
        };

        inline constexpr std::size_t inventory_limit = 2 * 1024 * 1024;
        inline constexpr auto receipt_file = "verified-show-pc-move.bin";

        std::optional<versions::inventory> parse_inventory(std::string_view bytes, std::string_view version);
        bool save(const places& where, const receipt& verified);
        std::optional<receipt> load(const places& where);

        // The files and their ancestors deny write/rename while these handles are held.
        using launch_pins = std::vector<show23::input_paths::location>;
        std::optional<launch_pins> verify(const std::filesystem::path& exe, const std::filesystem::path& data,
                                          const receipt& expected);
        bool clear_entry_directory(const std::filesystem::path& exe);
    }
}
