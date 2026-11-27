#include "std_include.hpp"
#include "test.hpp"
#include "commands/game_status.hpp"
#include "games/dry_run.hpp"
#include "show23/play_session.hpp"

#include <rapidjson/writer.h>
#include <utils/finally.hpp>
#include <utils/property_keys.hpp>
#include <versions/records.hpp>

namespace
{
    constexpr auto digest_a = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    constexpr auto digest_b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    std::string json_text(const rapidjson::Document& json)
    {
        rapidjson::StringBuffer bytes;
        rapidjson::Writer writer(bytes);
        json.Accept(writer);
        return bytes.GetString();
    }
}

TEST(game_record_matches_028)
{
    const show23::game_record record{
        {LR"(C:\Fixture\Base)", "1.00", 42, digest_a, {1, 2, 3, 4}},
        show23::game_folder{LR"(C:\Fixture\Update)", "1.21", 43, digest_b, {5, 6, 7, 8}},
        "2026-01-02T03:04:05Z", false};
    CHECK(show23::encode_game(record) ==
        R"({"schema":1,"title_id":"CUSA35521","mode":"in_place","base":{"path":"C:\\Fixture\\Base","version":"1.00","executable":{"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","size":42},"directory_bytes":{"PS4":1,"CROSS":2,"FLUX":3,"FRONTEND":4}},"update":{"path":"C:\\Fixture\\Update","version":"1.21","executable":{"sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","size":43},"directory_bytes":{"PS4":5,"CROSS":6,"FLUX":7,"FRONTEND":8}},"created_utc":"2026-01-02T03:04:05Z"})" "\n");
    auto installed = record;
    installed.installed = true;
    installed.update.reset();
    CHECK(show23::encode_game(installed) ==
        R"({"schema":1,"title_id":"CUSA35521","mode":"installed","base":{"path":"C:\\Fixture\\Base","version":"1.00","executable":{"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","size":42},"directory_bytes":{"PS4":1,"CROSS":2,"FLUX":3,"FRONTEND":4}},"created_utc":"2026-01-02T03:04:05Z"})" "\n");
}

TEST(version_inventory_matches_028)
{
    const versions::inventory value{"0.2.8", "stable", 1, {{"show23-pc-launcher.exe", digest_a, 42}}, {}};
    CHECK(versions::encode(value) == "show23-pc version 1\nversion 0.2.8\nchannel stable\nbootstrap 1\n"
        "file aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa 42 show23-pc-launcher.exe\n"
        "end 5e1ff5f4899b77d10373c3f7d12e37a1d6968417107c3250deded190135752d5\n");
}

TEST(version_pointer_and_request_match_028)
{
    const versions::pointer pointer{"0.2.8", "", "0.2.9-beta.1", 1, "0123456789abcdef",
        {{"0.2.7", digest_a, "damaged:ui/main.html"}}};
    CHECK(versions::encode(pointer) == "show23-pc pointer 1\ncurrent 0.2.8\nprevious -\ntrial 0.2.9-beta.1\n"
        "starts 1\nlast-request 0123456789abcdef\n"
        "failed 0.2.7 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa damaged:ui/main.html\n"
        "end 96858e6864864e08b66fa960c0579ee3d76bbae6cae3924083b9086b3e3945e5\n");
    const versions::request request{"0123456789abcdef", "0.2.9-beta.1", "retry"};
    CHECK(versions::encode(request) == "show23-pc request 1\nid 0123456789abcdef\ntrial 0.2.9-beta.1\nreason retry\n"
        "end 8f74607ed3e8b7f8b9f17a13cc99f78b3cd1209697bc01983776fea7cd96498d\n");
}

TEST(version_notice_and_channel_match_028)
{
    CHECK(versions::encode_notices(0) == "show23-pc notice 1\n");
    CHECK(versions::encode_notices(31) ==
        "show23-pc notice 1\nrebuilt\ninvalid-request\nignored-older\ncounter-write\nfallback-write\n");
    const auto root = versions::fs::temp_directory_path() / ("channel-golden-" + versions::request_id());
    if (!versions::fs::create_directory(root)) throw std::runtime_error("Could not create test directory.");
    const auto cleanup = utils::finally([&] { std::error_code error; versions::fs::remove_all(root, error); });
    CHECK(versions::write_channel(root, versions::update_channel::stable));
    CHECK(versions::read_record(root / "channel.txt") == "show23-pc channel 1\nstable\n");
    CHECK(versions::write_channel(root, versions::update_channel::beta));
    CHECK(versions::read_record(root / "channel.txt") == "show23-pc channel 1\nbeta\n");
}

TEST(version_confirmations_match_028)
{
    const auto root = versions::fs::temp_directory_path() / ("confirmation-golden-" + versions::request_id());
    if (!versions::fs::create_directory(root)) throw std::runtime_error("Could not create test directory.");
    const auto cleanup = utils::finally([&] { std::error_code error; versions::fs::remove_all(root, error); });
    const auto path = root / "confirmed" / "0.2.8.txt";
    CHECK(versions::write_confirmation(root, "0.2.8", digest_a));
    CHECK(versions::read_record(path) == "show23-pc confirmed 1\nfolder 0.2.8\n"
        "inventory aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
        "end 70c4b9d69f1547be195781b431c740dc9e8c68cde0da592d1c12597ddfda5dea\n");
    CHECK(versions::detail::persist_confirmation(root, "0.2.8",
        {digest_a, {{"show23-pc-launcher.exe", 42, 10, 11, 12, 13}}, 123}));
    CHECK(versions::read_record(path) == "show23-pc confirmed 2\nfolder 0.2.8\n"
        "inventory aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
        "confirmed-at 123\nfile 42 10 11 12 13 show23-pc-launcher.exe\n"
        "end 502d283c988bd35fede62104289f6d592ea0ad1a9d852c05f4c0334aaae5b466\n");
}

TEST(property_keys_match_028)
{
    using namespace property_keys;
    constexpr std::array<std::string_view, 13> keys{
        SHORTCUT_CREATED, START_MENU_SHORTCUT_CREATED, AUTO_SHORTCUTS, OFFLINE_MODE, UPDATE_CHANNEL, LANGUAGE,
        UNPACKER, UNPACKER_CONSENT, PLAYER_NAME, CARDS_OFFERED, RESOLUTION, FULLSCREEN, INSTALL};
    constexpr std::array<std::string_view, 13> expected{
        "launcher-shortcut-created", "launcher-start-menu-shortcut-created", "launcher-auto-shortcuts",
        "launcher-offline-mode", "launcher-update-channel", "launcher-language", "show23-unpacker",
        "show23-unpacker-consent", "show23-player-name", "show23-cards-offered", "show23-resolution",
        "show23-fullscreen", "show23-install"};
    CHECK(keys == expected);
}

TEST(play_engine_launch_plan_matches_028)
{
    const show23::fs::path install = LR"(C:\Fixture Install)";
    const show23::fs::path engine = install / LR"(runtime\0.2.8\emulator)";
    const show23::fs::path base = LR"(C:\Fixture Base)";
    const show23::play_request request{install, base, {}, {}, engine, true, "Local Player", {"720p", 1280, 720}, "0.2.8"};
    const show23::launch_paths paths{
        LR"(C:\Fixture Install\runtime\0.2.8\emulator\bb-probe.exe)",
        LR"(C:\Fixture Install\data\engine-cache\CUSA35521\fixture\boot-linked.bin)",
        LR"(C:\Fixture Install\data\engine-cache\CUSA35521\fixture\content.bin)", base,
        LR"(C:\Fixture Install\data\profiles\default\engine)",
        LR"(C:\Fixture Install\data\profiles\default\engine\user)",
        LR"(C:\Fixture Install\data\profiles\default\server\ca.pem)", LR"(C:\Fixture Install\data\logs)"};
    const auto plan = show23::build_launch_plan(request, paths);
    CHECK(plan.executable.native() == LR"(C:\Fixture Install\runtime\0.2.8\emulator\bb-probe.exe)");
    CHECK(plan.directory.native() == LR"(C:\Fixture Install\runtime\0.2.8\emulator)");
    const std::array<std::wstring, 11> args{
        LR"(C:\Fixture Install\data\engine-cache\CUSA35521\fixture\boot-linked.bin)", L"--content-profile",
        LR"(C:\Fixture Install\data\engine-cache\CUSA35521\fixture\content.bin)", L"--app0", LR"(C:\Fixture Base)",
        L"--user", LR"(C:\Fixture Install\data\profiles\default\engine\user)", L"--timeout", L"0",
        L"--show23-local-ca", LR"(C:\Fixture Install\data\profiles\default\server\ca.pem)"};
    CHECK(plan.arguments == args);
    const std::array<show23::environment_entry, 17> expected{{
        {L"BB_CONFIG", LR"(C:\Fixture Install\data\profiles\default\engine\bbport.ini)"},
        {L"BB_INPUT_CONFIG", LR"(C:\Fixture Install\data\profiles\default\engine\input.ini)"},
        {L"BB_GPU_USER_DIR", LR"(C:\Fixture Install\data\profiles\default\engine\user)"},
        {L"BB_VBLANK_HZ", L"0"}, {L"BB_FPS_LIMIT", L"120"}, {L"BB_PRESENT_MODE", L"Mailbox"},
        {L"BB_READBACK_SMALL_BUFFERS", L"1"}, {L"BB_READBACK_SMALL_GATE", L"1"}, {L"BB_READBACK_SMALL_MAX", L"4096"},
        {L"BB_READBACK_TARGETS", L"256x512"}, {L"BB_UPNP", L"0"}, {L"BB_LOG_BUFFER", L"1"},
        {L"BB_WINDOW_SIZE", L"1280x720"}, {L"BB_FULLSCREEN", L"1"}, {L"BB_USER_NAME", L"Local Player"},
        {L"TEMP", LR"(C:\Fixture Install\data\logs)"}, {L"TMP", LR"(C:\Fixture Install\data\logs)"}
    }};
    CHECK(plan.environment == expected);
    CHECK(plan.ignored_environment_prefix == L"BB_");

    auto defaults = request;
    defaults.fullscreen = false;
    defaults.player_name.clear();
    defaults.display_resolution = show23::default_resolution;
    auto default_environment = expected;
    default_environment[12].second = L"1920x1080";
    default_environment[13].second = L"0";
    default_environment[14].second = L"Player";
    CHECK(show23::build_launch_plan(defaults, paths).environment == default_environment);
}

TEST(get_show23_json_matches_028)
{
    using show23::record_state;
    rapidjson::Document response;
    commands::write_game_status(response, std::nullopt, {}, {}, false);
    CHECK(json_text(response) ==
        R"({"checkingRuntime":false,"ready":false,"runtimeFresh":false,"runtimeRepairable":false,"runtimeInUse":false,"setUp":false,"gameMissing":false,"installedCopy":false,"firstStart":false,"sourcePath":"","version":"","updated":false,"folder":""})");

    const show23::fs::path install = LR"(C:\Fixture Install)";
    const show23::fs::path base = LR"(C:\Fixture Base)";
    const show23::game_record record{{base, "1.00", 42, digest_a, {}}, {}, "2026-01-02T03:04:05Z", false};
    commands::write_game_status(response, install, {record_state::invalid, base, record}, {}, false);
    CHECK(json_text(response) ==
        R"({"checkingRuntime":false,"ready":false,"runtimeFresh":false,"runtimeRepairable":false,"runtimeInUse":false,"setUp":false,"gameMissing":true,"installedCopy":false,"firstStart":false,"sourcePath":"C:\\Fixture Base","version":"","updated":false,"folder":"C:\\Fixture Install"})");

    commands::write_game_status(response, install, {record_state::ready, base, record}, {{}, true, false}, true);
    CHECK(json_text(response) ==
        R"({"checkingRuntime":true,"ready":false,"runtimeFresh":false,"runtimeRepairable":false,"runtimeInUse":false,"setUp":true,"gameMissing":false,"installedCopy":false,"firstStart":true,"sourcePath":"C:\\Fixture Base","version":"1.00","updated":false,"folder":"C:\\Fixture Install"})");

    auto updated = record;
    updated.installed = true;
    updated.base.path = install / LR"(data\games\CUSA35521\base)";
    updated.update = show23::game_folder{install / LR"(data\games\CUSA35521\update)", "1.21", 43, digest_b, {}};
    const show23::game_presence ready{record_state::ready, updated.base.path, updated};
    const parts::runtime_check runtime{true, false, false, "", "0.2.9", "0.2.7", true};
    commands::write_game_status(response, install, ready, {runtime, false, true}, false);
    CHECK(json_text(response) ==
        R"({"checkingRuntime":false,"ready":true,"runtimeFresh":false,"runtimeRepairable":false,"runtimeInUse":true,"runtimeUpdateVersion":"0.2.9","runtimeRollbackVersion":"0.2.7","runtimeRollbackBlocked":true,"setUp":true,"gameMissing":false,"installedCopy":true,"firstStart":false,"sourcePath":"C:\\Fixture Install\\data\\games\\CUSA35521\\base","version":"1.21","updated":true,"folder":"C:\\Fixture Install"})");

    const parts::runtime_check damaged{false, false, true, "Damaged runtime.", "", "", false};
    commands::write_game_status(response, install, ready, {damaged, false, false}, false);
    CHECK(json_text(response) ==
        R"({"checkingRuntime":false,"ready":false,"runtimeFresh":false,"runtimeRepairable":true,"runtimeInUse":false,"runtimeUpdateVersion":"","runtimeRollbackVersion":"","runtimeRollbackBlocked":false,"runtimeError":"Damaged runtime.","setUp":true,"gameMissing":false,"installedCopy":true,"firstStart":false,"sourcePath":"C:\\Fixture Install\\data\\games\\CUSA35521\\base","version":"1.21","updated":true,"folder":"C:\\Fixture Install"})");
}

TEST(show23_dry_run_plan_json)
{
    // The fallback plan is fully specified even before an install or its cache exists.
    const auto install = LR"(C:\Launcher Dry Run Golden)";
    CHECK(games::dry_run_plan(games::show23, install, "0.2.8") ==
        R"({"executable":"C:\\Launcher Dry Run Golden\\runtime\\0.2.8\\emulator\\bb-probe.exe",)"
        R"("arguments":["C:\\Launcher Dry Run Golden\\data\\engine-cache\\CUSA35521\\<cache-key>\\boot-linked.bin","--content-profile",)"
        R"("C:\\Launcher Dry Run Golden\\data\\engine-cache\\CUSA35521\\<cache-key>\\content.bin","--app0",)"
        R"("C:\\Launcher Dry Run Golden\\data\\games\\CUSA35521\\base","--user",)"
        R"("C:\\Launcher Dry Run Golden\\data\\profiles\\default\\engine\\user","--timeout","0","--show23-local-ca",)"
        R"("C:\\Launcher Dry Run Golden\\data\\profiles\\default\\server\\ca.pem"],)"
        R"("environment":{"BB_CONFIG":"C:\\Launcher Dry Run Golden\\data\\profiles\\default\\engine\\bbport.ini",)"
        R"("BB_INPUT_CONFIG":"C:\\Launcher Dry Run Golden\\data\\profiles\\default\\engine\\input.ini",)"
        R"("BB_GPU_USER_DIR":"C:\\Launcher Dry Run Golden\\data\\profiles\\default\\engine\\user",)"
        R"("BB_VBLANK_HZ":"0","BB_FPS_LIMIT":"120","BB_PRESENT_MODE":"Mailbox","BB_READBACK_SMALL_BUFFERS":"1",)"
        R"("BB_READBACK_SMALL_GATE":"1","BB_READBACK_SMALL_MAX":"4096","BB_READBACK_TARGETS":"256x512","BB_UPNP":"0",)"
        R"("BB_LOG_BUFFER":"1","BB_WINDOW_SIZE":"1920x1080","BB_FULLSCREEN":"0","BB_USER_NAME":"Player",)"
        R"("TEMP":"C:\\Launcher Dry Run Golden\\data\\logs","TMP":"C:\\Launcher Dry Run Golden\\data\\logs"},)"
        R"("workingDirectory":"C:\\Launcher Dry Run Golden\\runtime\\0.2.8\\emulator"})" "\n");
}
