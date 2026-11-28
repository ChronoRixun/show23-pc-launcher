#include "std_include.hpp"
#include "test.hpp"
#include "updater/launcher_move.hpp"
#include <brand.hpp>

#include <string>
#include <vector>

namespace
{
    using launcher_move::zip_item;
    constexpr auto version = "1.0.0-beta.1";

    std::string stem() { return brand::move_archive_stem(version) + "/"; }

    std::vector<zip_item> package(std::vector<zip_item> extra = {})
    {
        const auto top = stem();
        const auto slot = top + "show-pc/versions/" + version + "/";
        std::vector<zip_item> items{
            {top + "README.txt", false, 10},
            {top + "SHA256SUMS.txt", false, 10},
            {top + "manual/play.cmd", false, 10},
            {top + "show-pc.exe", false, 100},
            {top + "show-pc/portable.marker", false, 0},
            {slot + "version.txt", false, 50},
            {slot + "show-pc-launcher.exe", false, 200},
            {slot + "ui/main.html", false, 5},
        };
        items.insert(items.end(), extra.begin(), extra.end());
        return items;
    }

    parts::manifest receipt()
    {
        parts::manifest value{};
        value.part = parts::id::launcher;
        value.version = version;
        value.channel = release_channel::channel::beta;
        value.min_launcher = "0.2.0";
        value.files = {{brand::move_archive_stem(version) + ".zip", 1234, std::string(64, 'a')}};
        return value;
    }
}

TEST(move_downloads_only_the_show_pc_launcher_release)
{
    using launcher_move::download_allowed;
    constexpr auto origin = "https://github.com";
    constexpr auto repo = "ChronoRixun/show-pc-launcher";
    const std::string base = "https://github.com/ChronoRixun/show-pc-launcher/releases/download/";
    CHECK(std::string_view(brand::move_repository) == repo);
    CHECK(download_allowed(base + "v1.0.0-beta.1/show-pc-1.0.0-beta.1-win64-native-portable.zip", origin, repo));
    CHECK(download_allowed(base + "v1.0.0/launcher.json", origin, repo));
    CHECK(download_allowed(base + "v1.0.0/SHA256SUMS.txt", origin, repo));
    CHECK(!download_allowed("https://github.com/ChronoRixun/show23-pc-launcher/releases/download/v0.3.0/launcher.json", origin, repo));
    CHECK(!download_allowed("https://github.com/ChronoRixun/show-pc-launcher-copy/releases/download/v1.0.0/launcher.json", origin, repo));
    CHECK(!download_allowed("https://github.com/chronorixun/show-pc-launcher/releases/download/v1.0.0/launcher.json", origin, repo));
    CHECK(!download_allowed("http://github.com/ChronoRixun/show-pc-launcher/releases/download/v1.0.0/launcher.json", origin, repo));
    CHECK(!download_allowed("https://github.com.example/ChronoRixun/show-pc-launcher/releases/download/v1.0.0/launcher.json", origin, repo));
    CHECK(!download_allowed("https://github.com/ChronoRixun/show-pc-launcher/releases/latest/launcher.json", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/../../../other/releases/download/v1/launcher.json", origin, repo));
    CHECK(!download_allowed(base + "../launcher.json", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/sub/launcher.json", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/launcher.json?x=1", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/launcher.json#x", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/launcher%2ejson", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0\\launcher.json", origin, repo));
    CHECK(!download_allowed(base + "v1.0.0/launcher.json", "", repo));
    CHECK(download_allowed("http://127.0.0.1:4100/ChronoRixun/show-pc-launcher/releases/download/v1/a.zip",
                           "http://127.0.0.1:4100", repo));
    CHECK(!download_allowed("http://127.0.0.1:4101/ChronoRixun/show-pc-launcher/releases/download/v1/a.zip",
                            "http://127.0.0.1:4100", repo));
}

TEST(move_receipt_must_describe_the_selected_zip)
{
    using launcher_move::receipt_error;
    const auto zip = brand::move_archive_stem(version) + ".zip";
    CHECK(receipt_error(receipt(), version, true, zip, 1234).empty());
    auto other = receipt();
    other.part = parts::id::server;
    CHECK(!receipt_error(other, version, true, zip, 1234).empty());
    CHECK(!receipt_error(receipt(), "1.0.0-beta.2", true, zip, 1234).empty());
    CHECK(!receipt_error(receipt(), version, false, zip, 1234).empty());
    CHECK(!receipt_error(receipt(), version, true, zip, 1235).empty());
    CHECK(!receipt_error(receipt(), version, true, "show23-pc-1.0.0-beta.1-win64-native-portable.zip", 1234).empty());
    other = receipt();
    other.files.push_back(other.files.front());
    CHECK(!receipt_error(other, version, true, zip, 1234).empty());
    other = receipt();
    other.channel = release_channel::channel::stable;
    CHECK(!receipt_error(other, version, true, zip, 1234).empty());
}

TEST(move_reads_the_checksum_line)
{
    using launcher_move::expected_sha256;
    const std::string hash(64, 'b');
    const std::string upper(64, 'C');
    CHECK(expected_sha256(hash + "  a.zip\n", "a.zip") == hash);
    CHECK(expected_sha256("x\r\n" + hash + " *a.zip\r\n", "a.zip") == hash);
    CHECK(expected_sha256(upper + "  a.zip\n", "a.zip") == std::string(64, 'c'));
    CHECK(expected_sha256(hash + "  b.zip\n", "a.zip").empty());
    CHECK(expected_sha256(std::string(63, 'b') + "  a.zip\n", "a.zip").empty());
    CHECK(expected_sha256(std::string(64, 'g') + "  a.zip\n", "a.zip").empty());
}

TEST(move_extracts_only_the_launcher_beside)
{
    using launcher_move::plan_extraction;
    const auto plan = plan_extraction(package(), version, "show-pc");
    CHECK(static_cast<bool>(plan));
    std::vector<std::string> targets;
    for (const auto& file : plan.files) targets.push_back(file.target);
    CHECK((targets == std::vector<std::string>{"show-pc.exe", "show-pc/portable.marker",
        "show-pc/versions/1.0.0-beta.1/version.txt", "show-pc/versions/1.0.0-beta.1/show-pc-launcher.exe",
        "show-pc/versions/1.0.0-beta.1/ui/main.html"}));
    CHECK(plan.expanded == 355);
    CHECK(plan.files.front().item == 3);

    // A test instance's folder carries its suffix; the ZIP's own folder is still show-pc/.
    const auto test = plan_extraction(package(), version, "show-pc-test-bridge");
    CHECK(static_cast<bool>(test) && test.files[1].target == "show-pc-test-bridge/portable.marker");

    CHECK(!plan_extraction(package({{"elsewhere/show-pc.exe", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "show-pc/../evil.txt", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "show-pc/user/../../x", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "show-pc/C:/x", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "show-pc/con.txt", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "SHOW-PC.EXE", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "show-pc/Portable.marker", false, 1}}), version, "show-pc"));
    CHECK(!plan_extraction(package({{stem() + "show-pc/link", false, 1, 3u << 8, 0120777u << 16}}), version, "show-pc"));
    CHECK(static_cast<bool>(plan_extraction(package({{stem() + "show-pc/data/", true, 0, 3u << 8, 040755u << 16}}), version, "show-pc")));
    CHECK(!plan_extraction(package({{stem() + "show-pc/huge.bin", false, 9ull * 1024 * 1024 * 1024}}), version, "show-pc"));
    CHECK(!plan_extraction(package(), "1.0.0-beta.2", "show-pc"));
    CHECK(!plan_extraction(package(), "not a version", "show-pc"));

    for (const auto* required : {"show-pc.exe", "show-pc/portable.marker", "version.txt", "show-pc-launcher.exe"})
    {
        auto items = package();
        std::erase_if(items, [&](const zip_item& item) { return item.name.ends_with(required); });
        CHECK(!plan_extraction(items, version, "show-pc"));
    }
}

TEST(move_checks_the_version_inventory_header)
{
    using launcher_move::inventory_header;
    CHECK(inventory_header("show-pc version 1\nversion 1.0.0-beta.1\nchannel beta\nbootstrap 1\n", version));
    CHECK(inventory_header("show-pc version 1\r\nversion 1.0.0-beta.1\r\nchannel beta\r\n", version));
    CHECK(!inventory_header("show23-pc version 1\nversion 1.0.0-beta.1\nchannel beta\n", version));
    CHECK(!inventory_header("show-pc version 1\nversion 1.0.0\nchannel stable\n", version));
    CHECK(!inventory_header("", version));
}

TEST(move_request_and_import_record)
{
    using launcher_move::encode_request;
    using launcher_move::import_finished;
    const std::filesystem::path root(LR"(D:\Games\Old Launcher\show23-pc)");
    CHECK(encode_request(root) == "D:\\Games\\Old Launcher\\show23-pc\r\n");
    CHECK(encode_request(std::filesystem::path(L"D:\\Spiele\\\u00c4lter\\show23-pc")) == "D:\\Spiele\\\xc3\x84lter\\show23-pc\r\n");

    const std::string done = "show-pc migrated 1\ntime 2026-11-28T10:00:00Z\nsource D:\\Games\\Old Launcher\\show23-pc\n"
                             "install D:\\Games\\Install\nruntime 0.2.8\nkey show23-install\nchannel beta\n";
    CHECK(import_finished(done, root));
    CHECK(import_finished(done, std::filesystem::path(LR"(d:\games\old launcher\SHOW23-PC\)")));
    CHECK(import_finished(done, std::filesystem::path(LR"(D:/Games/Old Launcher/show23-pc)")));
    CHECK(!import_finished(done, std::filesystem::path(LR"(D:\Games\Other\show23-pc)")));
    CHECK(!import_finished("show23-pc migrated 1\nsource D:\\Games\\Old Launcher\\show23-pc\n", root));
    CHECK(!import_finished("show-pc migrated 2\nsource D:\\Games\\Old Launcher\\show23-pc\n", root));
    CHECK(!import_finished("show-pc migrated 1\nsource relative\\show23-pc\n", root));
    CHECK(!import_finished("", root));
    CHECK(import_finished("show-pc migrated 1\r\nsource D:\\Games\\Old Launcher\\show23-pc\r\n", root));
}
