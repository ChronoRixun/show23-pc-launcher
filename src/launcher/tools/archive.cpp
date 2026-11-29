#include "std_include.hpp"
#include "archive.hpp"
#include "show23/input_paths.hpp"

#include <utils/finally.hpp>
#include <utils/string.hpp>

#include <miniz.h>

namespace archive
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace paths = show23::input_paths;

        // A relative path made only of plain names: no root, drive, "." or ".." part.
        std::optional<std::filesystem::path> safe_relative(std::string name)
        {
            std::replace(name.begin(), name.end(), '\\', '/');
            if (name.empty() || name.front() == '/' || name.find(':') != std::string::npos)
            {
                return std::nullopt;
            }
            std::filesystem::path result;
            std::size_t start = 0;
            while (start <= name.size())
            {
                const auto end = std::min(name.find('/', start), name.size());
                const auto part = name.substr(start, end - start);
                if (!part.empty() && (part.back() == '.' || part.back() == ' ' ||
                    part.find_first_of("<>\"|?*") != part.npos ||
                    std::any_of(part.begin(), part.end(), [](unsigned char c) { return c < 32; })))
                {
                    return std::nullopt;
                }
                if (!part.empty())
                {
                    const auto stem = utils::string::to_lower(part.substr(0, part.find('.')));
                    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                        (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                         stem.back() >= '0' && stem.back() <= '9'))
                        return std::nullopt;
                    result /= utils::string::utf8_to_path(part);
                }
                start = end + 1;
            }
            if (result.empty())
            {
                return std::nullopt;
            }
            return result;
        }

        bool space_for(const fs::path& directory, std::uint64_t bytes, const zip_limits& limits)
        {
            const auto available = limits.free_space ? limits.free_space(directory) : paths::free_space(directory);
            return available && *available >= limits.reserve_bytes && bytes <= *available - limits.reserve_bytes;
        }

        struct entry
        {
            std::string name;
            fs::path relative;
            std::uint64_t bytes;
            bool directory;
        };

        struct zip_sink
        {
            HANDLE output;
            const fs::path& directory;
            const zip_limits& limits;
            std::uint64_t remaining;
            std::uint64_t& total_remaining;
            bool disk_full{};
        };

        size_t write_to_file(void* opaque, mz_uint64, const void* data, const size_t size)
        {
            auto& sink = *static_cast<zip_sink*>(opaque);
            if (size > sink.remaining || size > sink.total_remaining || size > MAXDWORD) return 0;
            if (!space_for(sink.directory, size, sink.limits))
            {
                sink.disk_full = true;
                return 0;
            }
            DWORD written{};
            if (!WriteFile(sink.output, data, static_cast<DWORD>(size), &written, nullptr) || written != size) return 0;
            sink.remaining -= size;
            sink.total_remaining -= size;
            return size;
        }
    }

    std::string extract_zip(const fs::path& source, const fs::path& into, const zip_limits& limits)
    {
        std::error_code error;
        const auto archive_size = fs::file_size(source, error);
        FILE* file = nullptr;
        if (error || _wfopen_s(&file, source.c_str(), L"rb") != 0 || !file) return "Could not open the mod ZIP.";
        const auto close = utils::finally([file] { fclose(file); });
        mz_zip_archive zip{};
        if (!mz_zip_reader_init_cfile(&zip, file, archive_size, 0)) return "Could not open the mod ZIP.";
        const auto end = utils::finally([&zip] { mz_zip_reader_end(&zip); });

        const auto count = mz_zip_reader_get_num_files(&zip);
        if (count > limits.entries) return "The mod ZIP contains too many entries.";
        std::vector<entry> entries;
        entries.reserve(count);
        std::uint64_t expanded{};
        for (mz_uint index = 0; index < count; ++index)
        {
            mz_zip_archive_file_stat stat{};
            if (!mz_zip_reader_file_stat(&zip, index, &stat) || !stat.m_is_supported)
                return "The mod ZIP contains an invalid or unsafe entry.";
            const std::string name(stat.m_filename);
            const auto relative = safe_relative(name);
            const auto unix_type = (stat.m_external_attr >> 16) & 0170000u;
            if (!relative || mz_zip_reader_get_filename(&zip, index, nullptr, 0) != name.size() + 1 ||
                ((stat.m_version_made_by >> 8) == 3 && unix_type != 0 &&
                 unix_type != (stat.m_is_directory ? 0040000u : 0100000u)) ||
                (stat.m_is_directory && stat.m_uncomp_size != 0))
                return "The mod ZIP contains an invalid or unsafe entry.";
            if (stat.m_uncomp_size > limits.file_bytes) return "A file in the mod ZIP is too large.";
            if (stat.m_uncomp_size > limits.total_bytes - expanded) return "The mod ZIP would expand to too much data.";
            expanded += stat.m_uncomp_size;
            entries.push_back({name, *relative, stat.m_uncomp_size, stat.m_is_directory != 0});
        }

        const auto destination = paths::inspect(into, true);
        if (destination.error != paths::path_error::none || destination.present)
            return "The mod staging folder is unsafe or already exists.";
        if (!space_for(destination.existing, expanded, limits))
            return "There is not enough free disk space to unpack the mod ZIP and keep the disk reserve.";
        if (!CreateDirectoryW(paths::extended(destination.path).c_str(), nullptr))
            return "Could not create the mod staging folder.";
        auto cleanup = utils::finally([&] { fs::remove_all(destination.path, error); });
        const auto root = paths::inspect(destination.path);
        if (!root.directory || root.error != paths::path_error::none) return "The mod staging folder is unsafe.";

        auto remaining = expanded;
        for (mz_uint index = 0; index < count; ++index)
        {
            const auto& entry = entries[index];
            const auto target = root.path / entry.relative;
            if (!space_for(root.path, entry.bytes, limits))
                return "The mod ZIP reached the disk free space reserve.";
            const auto parent = paths::ensure_directory(entry.directory ? target : target.parent_path());
            if (parent.error != paths::path_error::none || !parent.directory)
                return "Could not create a mod ZIP directory.";
            if (entry.directory) continue;
            const paths::handle output(CreateFileW(paths::extended(parent.path / target.filename()).c_str(),
                GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!output) return std::format("Could not create {} while unpacking the mod ZIP.", entry.name);
            zip_sink sink{output.get(), parent.path, limits, entry.bytes, remaining};
            if (!mz_zip_reader_extract_to_callback(&zip, index, write_to_file, &sink, 0) || sink.remaining != 0)
            {
                if (sink.disk_full) return "The mod ZIP reached the disk free space reserve.";
                return std::format("Could not unpack {} from the mod ZIP.", entry.name);
            }
        }
        if (!space_for(root.path, 0, limits)) return "The mod ZIP reached the disk free space reserve.";
        cleanup.cancel();
        return {};
    }
}
