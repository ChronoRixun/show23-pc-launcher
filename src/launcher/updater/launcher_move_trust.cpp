#include "std_include.hpp"
#include "launcher_move.hpp"
#include "launcher_move_trust.hpp"

#include <utils/finally.hpp>
#include <utils/string.hpp>

#include <wincrypt.h>

#include <charconv>
#include <set>
#include <sstream>

namespace launcher_move::trust
{
    namespace
    {
        namespace paths = show23::input_paths;
        constexpr auto receipt_limit = 4096;

        bool sha256_text(std::string_view text)
        {
            return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == text.npos;
        }

        std::string protect(const places& where, std::string_view bytes, bool encrypt)
        {
            if (bytes.empty() || bytes.size() > receipt_limit) return {};
            // User-scope DPAPI also authenticates the receipt when the old launcher is portable
            // and its data folder is writable by another Windows account.
            auto context = "show23-pc verified move 1\n" + encode_request(where.old_root) + encode_request(where.exe);
            DATA_BLOB entropy{static_cast<DWORD>(context.size()), reinterpret_cast<BYTE*>(context.data())};
            DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()))};
            DATA_BLOB output{};
            const auto flags = CRYPTPROTECT_UI_FORBIDDEN;
            const auto ok = encrypt ? CryptProtectData(&input, nullptr, &entropy, nullptr, nullptr, flags, &output) :
                CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, flags, &output);
            if (!ok) return {};
            const auto release = utils::finally([&] { LocalFree(output.pbData); });
            return {reinterpret_cast<const char*>(output.pbData), output.cbData};
        }

        bool pin_file(launch_pins& pins, const fs::path& path, std::uint64_t length, std::string_view sha256)
        {
            auto pinned = paths::inspect(path, false, true);
            if (!pinned.present || pinned.error != paths::path_error::none || pinned.directory ||
                pinned.length != length || paths::sha256(pinned) != sha256) return false;
            pins.push_back(std::move(pinned));
            return true;
        }
    }

    std::optional<versions::inventory> parse_inventory(std::string_view bytes, std::string_view version)
    {
        auto inventory = versions::parse_inventory(bytes, brand::move_record_prefix, brand::move_slot_executable);
        if (!inventory || inventory->version != version || inventory->bootstrap != versions::bootstrap_version) return {};
        return inventory;
    }

    bool save(const places& where, const receipt& verified)
    {
        const auto data = verified.version + "\n" + verified.entry_sha256 + "\n" +
            verified.inventory_sha256 + "\n" + std::to_string(verified.entry_size) + "\n";
        const auto sealed = protect(where, data, true);
        const auto directory = paths::ensure_directory(where.old_root / "user");
        return !sealed.empty() && paths::atomically_write(directory, receipt_file, sealed);
    }

    std::optional<receipt> load(const places& where)
    {
        const auto bytes = versions::read_record(where.old_root / "user" / receipt_file, receipt_limit);
        std::istringstream plaintext(protect(where, bytes, false));
        receipt verified;
        std::string size;
        if (!std::getline(plaintext, verified.version) || !std::getline(plaintext, verified.entry_sha256) ||
            !std::getline(plaintext, verified.inventory_sha256) || !std::getline(plaintext, size) ||
            plaintext.peek() != EOF || !versions::valid_version(verified.version) ||
            !sha256_text(verified.entry_sha256) || !sha256_text(verified.inventory_sha256)) return {};
        const auto result = std::from_chars(size.data(), size.data() + size.size(), verified.entry_size);
        if (result.ec != std::errc{} || result.ptr != size.data() + size.size() || !verified.entry_size) return {};
        return verified;
    }

    std::optional<launch_pins> verify(const fs::path& exe, const fs::path& data, const receipt& expected)
    {
        launch_pins pins;
        if (!pin_file(pins, exe, expected.entry_size, expected.entry_sha256)) return {};
        if (!pin_file(pins, data / brand::portable_marker, 0, versions::sha256(""))) return {};
        const auto versions_root = data / "versions";
        const auto slot = versions_root / expected.version;
        auto inventory_pin = paths::inspect(slot / "version.txt", false, true);
        if (inventory_pin.error != paths::path_error::none || !inventory_pin.present || inventory_pin.directory ||
            inventory_pin.length > inventory_limit) return {};
        std::string bytes(static_cast<std::size_t>(inventory_pin.length), '\0');
        if (!paths::read_at(inventory_pin.pins.back().get(), 0, bytes) || versions::sha256(bytes) != expected.inventory_sha256)
            return {};
        const auto inventory = parse_inventory(bytes, expected.version);
        if (!inventory) return {};

        // The bootstrap can select slots through pointers, requests or discovery. Allow its usual
        // state files, while limiting every route to the single slot authenticated by this bridge.
        std::error_code error;
        for (fs::directory_iterator it(versions_root, error), end; !error && it != end; it.increment(error))
        {
            const auto name = utils::string::path_to_utf8(it->path().filename());
            if (versions::valid_folder(utils::string::to_lower(name)) && name != expected.version) return {};
        }
        if (error) return {};

        std::set<fs::path> listed{L"version.txt"};
        for (const auto& file : inventory->files)
        {
            const auto relative = utils::string::utf8_to_path(file.path);
            if (!pin_file(pins, slot / relative, file.size, file.sha256)) return {};
            listed.insert(relative.lexically_normal().make_preferred());
        }
        for (fs::recursive_directory_iterator it(slot, error), end; !error && it != end; it.increment(error))
        {
            const auto attributes = GetFileAttributesW(paths::extended(it->path()).c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
            const auto relative = it->path().lexically_relative(slot).make_preferred();
            if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) && !listed.erase(relative)) return {};
        }
        if (error || !listed.empty()) return {};
        // Hold the inventory as well as its payload through process creation.
        pins.push_back(std::move(inventory_pin));
        return pins;
    }

    bool clear_entry_directory(const fs::path& exe)
    {
        // The portable package has no entry-point DLLs or side-by-side overrides in this folder.
        const auto name = utils::string::to_lower(utils::string::path_to_utf8(exe.filename()));
        std::error_code error;
        for (fs::directory_iterator it(exe.parent_path(), error), end; !error && it != end; it.increment(error))
        {
            const auto leaf = utils::string::to_lower(utils::string::path_to_utf8(it->path().filename()));
            if (leaf.ends_with(".dll") || leaf == name + ".local" || leaf == name + ".manifest") return false;
        }
        return !error;
    }
}
