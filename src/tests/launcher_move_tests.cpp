#include "std_include.hpp"
#include "test.hpp"
#include "updater/launcher_move.hpp"
#include "updater/launcher_move_trust.hpp"
#include <brand.hpp>
#include <utils/finally.hpp>

#include <fstream>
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

TEST(move_requires_a_download_receipt_and_checks_the_sealed_inventory)
{
    namespace fs = std::filesystem;
    namespace trust = launcher_move::trust;
    const auto root = fs::temp_directory_path() / (L"show23-move-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    if (!fs::create_directory(root)) throw std::runtime_error("Could not create the move fixture folder");
    const auto cleanup = utils::finally([&] { std::error_code error; fs::remove_all(root, error); });
    const launcher_move::places where{root, root / "show-pc", root / "show-pc.exe", root / "show23-pc", "show-pc"};
    const auto slot = where.data / "versions" / version;
    const auto exe = slot / brand::move_slot_executable;
    const auto dll = slot / "cef" / "fixture.dll";
    const auto receipt_file = where.old_root / "user" / trust::receipt_file;
    fs::create_directories(receipt_file.parent_path());
    fs::create_directories(dll.parent_path());
    const auto write = [](const fs::path& path, std::string_view bytes)
    {
        std::ofstream file(path, std::ios::binary);
        if (!file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
            throw std::runtime_error("Could not write the move fixture");
    };
    write(where.exe, "entry");
    write(where.data / brand::portable_marker, "");
    write(exe, "slot");
    write(dll, "library");

    const std::string header = "show-pc version 1\nversion " + std::string(version) + "\nchannel beta\nbootstrap 1\n";
    const auto seal = [](std::string body) { return body + "end " + versions::sha256(body) + "\n"; };
    const auto body = header + "file " + versions::sha256("slot") + " 4 show-pc-launcher.exe\n" +
        "file " + versions::sha256("library") + " 7 cef/fixture.dll\n";
    const auto inventory = seal(body);
    CHECK(trust::parse_inventory(inventory, version));
    CHECK(!trust::parse_inventory(inventory, "1.0.0"));
    CHECK(!trust::parse_inventory(header, version));
    CHECK(!trust::parse_inventory(seal("show23-pc" + body.substr(7)), version));
    CHECK(!trust::parse_inventory(seal(header + "file " + versions::sha256("slot") + " 4 other.exe\n"), version));
    write(slot / "version.txt", inventory);

    const trust::receipt verified{version, versions::sha256("entry"), versions::sha256(inventory), 5};
    CHECK(!trust::load(where));
    CHECK(trust::save(where, verified));
    CHECK(trust::load(where) == verified);
    auto other = where;
    other.exe = where.exe.parent_path() / "other.exe";
    CHECK(!trust::load(other));
    {
        const auto pins = trust::verify(where.exe, where.data, verified);
        CHECK(pins);
        const show23::input_paths::handle writable(CreateFileW(where.exe.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(!writable);
    }

    write(where.exe, "alter");
    CHECK(!trust::verify(where.exe, where.data, verified));
    write(where.exe, "entry");
    write(dll, "changed");
    CHECK(!trust::verify(where.exe, where.data, verified));
    write(slot / "version.txt", seal(header + "file " + versions::sha256("slot") + " 4 show-pc-launcher.exe\n" +
        "file " + versions::sha256("changed") + " 7 cef/fixture.dll\n"));
    CHECK(!trust::verify(where.exe, where.data, verified));
    write(dll, "library");
    write(slot / "version.txt", inventory);
    write(slot / "extra.dll", "stand-in");
    CHECK(!trust::verify(where.exe, where.data, verified));
    fs::remove(slot / "extra.dll");
    fs::create_directory(slot.parent_path() / "1.0.0");
    CHECK(!trust::verify(where.exe, where.data, verified));
    fs::remove(slot.parent_path() / "1.0.0");
    CHECK(trust::verify(where.exe, where.data, verified));

    CHECK(trust::clear_entry_directory(where.exe));
    write(root / "extra.dll", "stand-in");
    CHECK(!trust::clear_entry_directory(where.exe));
    write(receipt_file, body);
    CHECK(!trust::load(where));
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
