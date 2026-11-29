#include "std_include.hpp"
#include "test.hpp"
#include "tools/archive.hpp"

#include <Windows.h>
#include <miniz.h>
#include <utils/finally.hpp>

namespace
{
    namespace fs = std::filesystem;

    struct zip_fixture
    {
        const fs::path root = fs::temp_directory_path() / (L"show23-zip-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        const fs::path source = root / "pack.zip";
        const fs::path staging = root / "staging";

        zip_fixture()
        {
            if (!fs::create_directory(root)) throw std::runtime_error("Could not create the ZIP fixture folder");
            auto cleanup = utils::finally([this] { std::error_code ignored; fs::remove_all(root, ignored); });
            FILE* stream{};
            if (_wfopen_s(&stream, source.c_str(), L"wb") != 0)
                throw std::runtime_error("Could not open the ZIP fixture");
            auto close = utils::finally([stream] { fclose(stream); });
            mz_zip_archive zip{};
            if (!mz_zip_writer_init_cfile(&zip, stream, 0)) throw std::runtime_error("Could not initialize the ZIP fixture");
            auto end = utils::finally([&zip] { mz_zip_writer_end(&zip); });
            if (!mz_zip_writer_add_mem(&zip, "pack/one.bin", "1234", 4, MZ_BEST_SPEED) ||
                !mz_zip_writer_add_mem(&zip, "pack/two.bin", "56", 2, MZ_BEST_SPEED) ||
                !mz_zip_writer_finalize_archive(&zip))
                throw std::runtime_error("Could not write the ZIP fixture");
            cleanup.cancel();
        }

        ~zip_fixture()
        {
            std::error_code ignored;
            fs::remove_all(root, ignored);
        }
    };
}

TEST(mod_zip_checks_all_limits_before_creating_staging)
{
    zip_fixture pack;
    const auto space = [](const fs::path&) -> std::optional<std::uint64_t> { return 1024; };
    for (const auto& [limits, message] : std::vector<std::pair<archive::zip_limits, std::string>>{
        {{1, 4, 6, 1, space}, "The mod ZIP contains too many entries."},
        {{2, 3, 6, 1, space}, "A file in the mod ZIP is too large."},
        {{2, 4, 5, 1, space}, "The mod ZIP would expand to too much data."},
        {{2, 4, 6, 1019, space}, "There is not enough free disk space to unpack the mod ZIP and keep the disk reserve."},
    })
    {
        CHECK(archive::extract_zip(pack.source, pack.staging, limits) == message);
        CHECK(!fs::exists(pack.staging));
    }
    CHECK(archive::extract_zip(pack.source, pack.staging, {2, 4, 6, 1, space}).empty());
    CHECK(fs::file_size(pack.staging / "pack/one.bin") == 4);
    CHECK(fs::file_size(pack.staging / "pack/two.bin") == 2);
}

TEST(mod_zip_cleans_staging_if_space_drops_during_a_callback)
{
    zip_fixture pack;
    bool reached_second_file{};
    const auto space = [&](const fs::path&) -> std::optional<std::uint64_t>
    {
        reached_second_file = fs::exists(pack.staging / "pack/two.bin");
        if (!reached_second_file) return 1024;
        CHECK(fs::file_size(pack.staging / "pack/one.bin") == 4);
        CHECK(fs::file_size(pack.staging / "pack/two.bin") == 0);
        return 1;
    };
    CHECK(archive::extract_zip(pack.source, pack.staging, {2, 4, 6, 1, space}) ==
        "The mod ZIP reached the disk free space reserve.");
    CHECK(reached_second_file);
    CHECK(!fs::exists(pack.staging));
}
