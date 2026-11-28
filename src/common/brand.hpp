#pragma once

// Also used by the Windows resources and the portable packager.
#define LAUNCHER_BRAND_ROOT "show23-pc"
#define LAUNCHER_BRAND_NAME "show23-pc launcher"
#define LAUNCHER_BRAND_CONTRIBUTORS "show23-pc launcher contributors"
#define LAUNCHER_BRAND_DEBUG_NAME "show23-pc launcher (DEBUG)"
#define LAUNCHER_BRAND_ENTRY_EXE "show23-pc.exe"
#define LAUNCHER_BRAND_BOOTSTRAP_BUILD_EXE "show23-pc-bootstrap.exe"
#define LAUNCHER_BRAND_SLOT_EXE "show23-pc-launcher.exe"
#define LAUNCHER_BRAND_REPOSITORY "ChronoRixun/show23-pc-launcher"
#define LAUNCHER_BRAND_PROJECT_URL "https://github.com/ChronoRixun/show23-pc-launcher"
#define LAUNCHER_BRAND_RECORD_PREFIX "show23-pc"
#define LAUNCHER_BRAND_VERSIONS "versions"
#define LAUNCHER_BRAND_ARCHIVE_SUFFIX "-win64-native-portable"
#define LAUNCHER_BRAND_PORTABLE_MARKER "portable.marker"

#ifndef RC_INVOKED
#include <string>
#include <string_view>

namespace brand
{
    inline constexpr auto name = LAUNCHER_BRAND_NAME;
    inline constexpr auto portable_root = LAUNCHER_BRAND_ROOT;
    inline constexpr auto appdata_folder = "show23-pc";
    inline constexpr auto entry_executable = LAUNCHER_BRAND_ENTRY_EXE;
    inline constexpr auto slot_executable = LAUNCHER_BRAND_SLOT_EXE;
    inline constexpr auto versions_folder = LAUNCHER_BRAND_VERSIONS;
    inline constexpr auto portable_versions_path = LAUNCHER_BRAND_ROOT "/" LAUNCHER_BRAND_VERSIONS;
    inline constexpr auto portable_marker = LAUNCHER_BRAND_PORTABLE_MARKER;
    inline constexpr auto bootstrap_mutex = "show23-pc";
    inline constexpr auto launcher_mutex = "show23-pc-app";
    inline constexpr auto properties_mutex = "show23-pc-properties-lock";
    inline constexpr auto app_user_model_id = L"show23-pc.launcher";
    inline constexpr auto shortcut_file = L"show23-pc launcher.lnk";
    inline constexpr auto shortcut_folder = L"show23-pc launcher";
    inline constexpr auto shortcut_description = "Launch " LAUNCHER_BRAND_NAME;
    inline constexpr auto log_file = "data/logs/show23-pc.log";
    inline constexpr auto cef_data = R"(user\cef-data)";
    inline constexpr auto load_order_comment = "# Content pack order, managed by " LAUNCHER_BRAND_NAME ".\r\n";
    inline constexpr auto user_agent = "show23-pc-launcher";
    inline constexpr auto launcher_repository = LAUNCHER_BRAND_REPOSITORY;
    inline constexpr auto runtime_repository = "ChronoRixun/show23-pc";
    inline constexpr auto releases_url = LAUNCHER_BRAND_PROJECT_URL "/releases";

    // Names stored in existing runtime installs and used by bundled manifests.
    inline constexpr auto runtime_lease_file = "runtime.lock";
    inline constexpr auto runtime_selection_file = "runtime.txt";
    inline constexpr auto runtime_history = "manifests/runtime-history";
    inline constexpr auto server_state_version_file = "server-state-version.txt";
    inline constexpr auto fresh_runtime_header = "show23-fresh-runtime-v1\n";
    inline constexpr auto repair_stage_prefix = ".show23-repair-";
    inline constexpr auto engine_executable = "bb-probe.exe";
    inline constexpr auto engine_preparer = "prepare.py";
    inline constexpr auto server_python = "python/python.exe";
    inline constexpr auto server_script = "olserver.py";

    // The neutral launcher this release offers to move to (updater/launcher_move.hpp). Its tree goes
    // beside this one: <top>\show-pc.exe and <top>\show-pc\. Only its release downloads are allowed.
    inline constexpr auto move_repository = "ChronoRixun/show-pc-launcher";
    inline constexpr auto move_root = "show-pc";
    inline constexpr auto move_entry_executable = "show-pc.exe";
    inline constexpr auto move_slot_executable = "show-pc-launcher.exe";
    inline constexpr auto move_record_prefix = "show-pc";
    inline constexpr auto move_display_name = "show-pc launcher";

    inline std::string archive_stem(std::string_view version)
    {
        return std::string(LAUNCHER_BRAND_ROOT "-").append(version).append(LAUNCHER_BRAND_ARCHIVE_SUFFIX);
    }

    inline std::string move_archive_stem(std::string_view version)
    {
        return std::string("show-pc-").append(version).append(LAUNCHER_BRAND_ARCHIVE_SUFFIX);
    }

    inline std::string archive_slot_prefix(std::string_view version)
    {
        return (archive_stem(version) + "/" LAUNCHER_BRAND_ROOT "/" LAUNCHER_BRAND_VERSIONS "/")
            .append(version).append("/");
    }
}
#endif
