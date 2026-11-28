#pragma once

#include "part_manifest.hpp"

#include <rapidjson/document.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The move to the show-pc launcher (docs/design.md, "Moving to the show-pc launcher"). Offered on Home,
// started only by the player:
//   1. refused while Play, card import, setup, Verify Files, a runtime change or a launcher update runs;
//   2. the newest show-pc launcher release of this launcher's update channel, from brand::move_repository
//      only (release_source::allowed_move_download_url);
//   3. downloaded and checked like this launcher's own updates: launcher.json, SHA256SUMS.txt, SHA-256;
//   4. extracted beside this launcher as <top>\show-pc.exe and <top>\show-pc\ (never over existing ones);
//   5. <top>\show-pc\user\migrate-from.txt names this launcher's data folder;
//   6. show-pc.exe is started and this launcher closes, so both of its named mutexes are gone long
//      before the show-pc import stops waiting for them (60 s);
//   7. once show-pc\user\migrated.txt says that import finished, the next start of this launcher turns
//      its own automatic shortcuts off. Nothing else in this launcher's tree changes.
// A test instance names the folder show-pc-test-<name>, the way show-pc names a test instance's data.
namespace launcher_move
{
    namespace fs = std::filesystem;

    inline constexpr auto request_file = "migrate-from.txt";
    inline constexpr auto done_file = "migrated.txt";
    inline constexpr auto work_folder = ".show-pc-move";

    // ---- rules (launcher_move_rules.cpp; no I/O) ----

    // <origin>/<repo>/releases/download/<tag>/<file>: one plain tag and file name, nothing else.
    bool download_allowed(std::string_view url, std::string_view origin, std::string_view repo);

    // "" when launcher.json describes exactly the selected release's ZIP.
    std::string receipt_error(const parts::manifest& receipt, std::string_view version, bool prerelease,
                              std::string_view zip, std::uint64_t size);

    // The "<hash>  <name>" or "<hash> *<name>" line of a SHA256SUMS.txt ("" when absent).
    std::string expected_sha256(std::string_view sums, std::string_view name);

    struct zip_item
    {
        std::string name;
        bool directory{};
        std::uint64_t size{};
        unsigned made_by{}, external{};
    };

    struct planned_file
    {
        std::size_t item{};
        std::string target; // relative to <top>: show-pc.exe or <data_name>/...
        std::uint64_t size{};
    };

    struct extraction_plan
    {
        std::vector<planned_file> files;
        std::uint64_t expanded{};
        std::string error;
        explicit operator bool() const { return error.empty(); }
    };

    // Only <stem>/show-pc.exe and <stem>/show-pc/... are written (show-pc/ as <data_name>/); the
    // package's README, manual scripts and checksum list stay in the ZIP. Every entry must be inside
    // <stem>/, safe and unique, and the tree must hold its portable marker, version inventory and launcher.
    extraction_plan plan_extraction(const std::vector<zip_item>& items, std::string_view version, std::string_view data_name);

    // The version inventory names show-pc and this version.
    bool inventory_header(std::string_view text, std::string_view version);

    std::string encode_request(const fs::path& old_root);
    // A finished show-pc import recorded in migrated.txt whose source is `old_root`.
    bool import_finished(std::string_view done, const fs::path& old_root);

    // ---- the move (launcher_move.cpp) ----

    // A reason the move cannot start now ("playing", "cards", ...), or nullptr.
    using busy_check = std::function<const char*()>;

    struct places
    {
        fs::path top, data, exe, old_root;
        std::string data_name;
    };
    places locate();

    bool eligible();
    void check();
    // nullptr when the download started, else why not.
    const char* start(const busy_check& busy);
    // Starts show-pc.exe (writing migrate-from.txt first when that tree has neither record). nullptr when
    // it started: the caller closes this launcher (close_soon()).
    const char* finish(const busy_check& busy);
    void close_soon();
    void write_status(rapidjson::Value& out, rapidjson::Document::AllocatorType& allocator);
    // On a confirmed start: the show-pc import is done, so stop recreating this launcher's shortcuts.
    bool note_moved();
    void stop();
}
