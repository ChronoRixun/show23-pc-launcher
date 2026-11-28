#include "std_include.hpp"
#include "launcher_move.hpp"
#include <brand.hpp>

#include <versions/records.hpp>
#include <utils/string.hpp>

#include <algorithm>
#include <cwctype>
#include <limits>
#include <set>
#include <sstream>

namespace launcher_move
{
    namespace
    {
        constexpr std::size_t max_files = 20000;
        constexpr std::uint64_t max_expanded = 8ull * 1024 * 1024 * 1024;

        std::string ascii_lower(std::string text)
        {
            for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            return text;
        }

        bool plain_part(const std::string_view part)
        {
            if (part.empty() || part.size() > 200 || part == "." || part == "..") return false;
            return std::ranges::all_of(part, [](const char c)
            {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '.' || c == '-' || c == '_' || c == '+';
            });
        }

        std::vector<std::string_view> lines(std::string_view text)
        {
            std::vector<std::string_view> result;
            while (!text.empty())
            {
                const auto end = text.find('\n');
                auto line = text.substr(0, end);
                if (line.ends_with('\r')) line.remove_suffix(1);
                result.push_back(line);
                if (end == text.npos) break;
                text.remove_prefix(end + 1);
            }
            return result;
        }

        std::wstring comparable(const fs::path& path)
        {
            auto text = path.lexically_normal().native();
            while (text.size() > 3 && (text.back() == L'\\' || text.back() == L'/')) text.pop_back();
            for (auto& c : text)
            {
                if (c == L'/') c = L'\\';
                c = static_cast<wchar_t>(std::towlower(c));
            }
            return text;
        }
    }

    bool download_allowed(const std::string_view url, const std::string_view origin, const std::string_view repo)
    {
        if (origin.empty() || repo.empty()) return false;
        const auto prefix = std::string(origin) + "/" + std::string(repo) + "/releases/download/";
        if (!url.starts_with(prefix)) return false;
        const auto rest = url.substr(prefix.size());
        const auto slash = rest.find('/');
        return slash != rest.npos && plain_part(rest.substr(0, slash)) && plain_part(rest.substr(slash + 1));
    }

    std::string receipt_error(const parts::manifest& receipt, const std::string_view version, const bool prerelease,
                              const std::string_view zip, const std::uint64_t size)
    {
        if (receipt.part != parts::id::launcher || receipt.version != version ||
            (receipt.channel == release_channel::channel::beta) != prerelease ||
            release_channel::is_prerelease(receipt.version) != prerelease ||
            receipt.files.size() != 1 || receipt.files.front().path != zip || receipt.files.front().size != size ||
            !size)
            return "The show-pc launcher's release manifest does not match its release.";
        return {};
    }

    std::string expected_sha256(const std::string_view sums, const std::string_view name)
    {
        for (const auto line : lines(sums))
        {
            if (line.size() < 66 || line[64] != ' ') continue;
            const auto hash = ascii_lower(std::string(line.substr(0, 64)));
            auto file = line.substr(64);
            file.remove_prefix((std::min)(file.find_first_not_of(' '), file.size()));
            if (file.starts_with('*')) file.remove_prefix(1);
            if (file == name && hash.find_first_not_of("0123456789abcdef") == hash.npos) return hash;
        }
        return {};
    }

    extraction_plan plan_extraction(const std::vector<zip_item>& items, const std::string_view version,
                                    const std::string_view data_name)
    {
        extraction_plan plan;
        const auto fail = [&](std::string message)
        {
            plan.files.clear();
            plan.error = std::move(message);
            return plan;
        };
        if (!versions::valid_version(version) || data_name.empty())
            return fail("The show-pc launcher release has no supported version.");
        const auto stem = brand::move_archive_stem(version) + "/";
        const std::string tree = std::string(brand::move_root) + "/";
        std::set<std::string> names;
        bool exe{}, marker{}, inventory{}, launcher{};
        const auto slot = "versions/" + std::string(version) + "/";
        for (std::size_t index = 0; index < items.size(); ++index)
        {
            const auto& item = items[index];
            std::string_view path(item.name);
            if (!path.starts_with(stem)) return fail("The show-pc launcher ZIP has an entry outside its release folder.");
            path.remove_prefix(stem.size());
            if (item.directory && path.ends_with('/')) path.remove_suffix(1);
            if (path.empty()) continue;
            const auto folded = ascii_lower(std::string(path));
            if ((folded == brand::move_entry_executable && path != brand::move_entry_executable) ||
                (folded.starts_with(tree) && !path.starts_with(tree)))
                return fail("The show-pc launcher ZIP contains an unsafe or duplicate entry.");
            std::string target;
            if (path == brand::move_entry_executable)
            {
                if (item.directory) return fail("The show-pc launcher ZIP has an invalid show-pc.exe.");
                target = brand::move_entry_executable;
                exe = true;
            }
            else if (path.starts_with(tree))
            {
                path.remove_prefix(tree.size());
                if (path.empty()) continue;
                if (!versions::safe_relative(path))
                    return fail("The show-pc launcher ZIP contains an unsafe entry.");
                target = std::string(data_name) + "/" + std::string(path);
                if (!item.directory)
                {
                    marker |= path == brand::portable_marker;
                    inventory |= path == slot + "version.txt";
                    launcher |= path == slot + brand::move_slot_executable;
                }
            }
            else continue; // README.txt, manual\, SHA256SUMS.txt: left in the ZIP
            const auto unix_type = (item.external >> 16) & 0170000u;
            if (((item.made_by >> 8) == 3 && unix_type != 0 && unix_type != (item.directory ? 0040000u : 0100000u)) ||
                !names.insert(ascii_lower(target)).second)
                return fail("The show-pc launcher ZIP contains an unsafe or duplicate entry.");
            if (item.directory) continue;
            if (plan.files.size() >= max_files || item.size > max_expanded - plan.expanded)
                return fail("The show-pc launcher ZIP is larger than expected.");
            plan.expanded += item.size;
            plan.files.push_back({index, std::move(target), item.size});
        }
        if (!exe || !marker || !inventory || !launcher)
            return fail("The show-pc launcher ZIP does not contain a complete portable launcher.");
        return plan;
    }

    bool inventory_header(const std::string_view text, const std::string_view version)
    {
        const auto rows = lines(text.substr(0, (std::min)(text.size(), std::size_t{4096})));
        return rows.size() >= 3 && rows[0] == std::string(brand::move_record_prefix) + " version 1" &&
            rows[1] == "version " + std::string(version);
    }

    std::string encode_request(const fs::path& old_root)
    {
        return utils::string::path_to_utf8(old_root.lexically_normal()) + "\r\n";
    }

    bool import_finished(const std::string_view done, const fs::path& old_root)
    {
        const auto rows = lines(done);
        if (rows.empty() || rows.front() != std::string(brand::move_record_prefix) + " migrated 1") return false;
        const auto wanted = comparable(old_root);
        return std::ranges::any_of(rows, [&](const std::string_view row)
        {
            if (!row.starts_with("source ") || row.size() == 7) return false;
            const auto source = utils::string::utf8_to_path(std::string(row.substr(7)));
            return source.is_absolute() && comparable(source) == wanted;
        });
    }
}
