#include "std_include.hpp"
#include <brand.hpp>
#include "launcher_move.hpp"
#include "launcher_move_trust.hpp"
#include "release_source.hpp"
#include "versioned_update_files.hpp"
#include "versioned_start.hpp"
#include "tools/checked_download.hpp"
#include "show23/child_process.hpp"

#include <versions/records.hpp>
#include <versions/update_fixture.hpp>
#include <utils/cryptography.hpp>
#include <utils/finally.hpp>
#include <utils/flags.hpp>
#include <utils/http.hpp>
#include <utils/logger.hpp>
#include <utils/properties.hpp>
#include <utils/property_keys.hpp>
#include <utils/string.hpp>
#include <utils/test_instance.hpp>

#include <miniz.h>

#include <condition_variable>
#include <cstdio>
#include <thread>

namespace launcher_move
{
    namespace
    {
        using release_channel::channel;
        namespace paths = show23::input_paths;
        constexpr auto sums_name = "SHA256SUMS.txt";
        constexpr auto manifest_name = "launcher.json";
        constexpr auto owner_name = "owner.txt";
        constexpr std::uint64_t manifest_limit = 256 * 1024;
        constexpr std::size_t record_limit = 64 * 1024;
        // The show-pc import waits 60 s for this launcher's mutexes; a stuck shutdown ends well before.
        constexpr auto exit_deadline = std::chrono::seconds(40);

        struct release
        {
            std::string version, tag, zip, zip_url, sums_url, manifest_url;
            std::uint64_t size{}, manifest_size{};
            bool prerelease{};
        };

        struct state_t
        {
            // idle, checking, available, unavailable, check-failed, downloading, extracting, ready, failed, started
            std::string state = "idle";
            std::optional<release> latest;
            std::uint64_t done{}, total{};
            std::string error;
            unsigned long pid{};
            bool working{};
            bool verification_failed{};
        };

        std::mutex mutex_;
        state_t state_;
        std::condition_variable work_ready_;
        std::function<void()> pending_;
        std::thread worker_;
        std::atomic_bool stopping_{};

        void run_worker()
        {
            for (;;)
            {
                std::function<void()> work;
                {
                    std::unique_lock lock(mutex_);
                    work_ready_.wait(lock, [] { return stopping_ || pending_; });
                    if (stopping_) return;
                    work = std::exchange(pending_, {});
                }
                work();
            }
        }

        void queue_locked(std::function<void()> work)
        {
            if (!worker_.joinable()) worker_ = std::thread(run_worker);
            state_.working = true;
            pending_ = std::move(work);
            work_ready_.notify_one();
        }

        bool offline()
        {
            return utils::flags::has_flag("offline") || utils::properties::load(property_keys::OFFLINE_MODE) == "true";
        }

        bool path_present(const fs::path& path)
        {
            const auto attributes = GetFileAttributesW(path.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES) return true;
            const auto error = GetLastError();
            return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
        }

        bool plain_directory(const fs::path& path)
        {
            std::error_code error;
            return versions::plain_path(path) && fs::is_directory(path, error);
        }

        // A virus scanner or indexer can hold a just-written file for a moment.
        bool move_path(const fs::path& from, const fs::path& to)
        {
            for (unsigned attempt = 0; attempt < 6; ++attempt)
            {
                if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
                const auto error = GetLastError();
                if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            return false;
        }

        enum class presence { none, partial, complete };

        presence present(const places& where)
        {
            const auto exe = path_present(where.exe), data = path_present(where.data);
            if (!exe && !data) return presence::none;
            std::error_code error;
            return exe && data && fs::is_regular_file(where.exe, error) && plain_directory(where.data) ?
                presence::complete : presence::partial;
        }

        bool moved(const places& where)
        {
            return import_finished(versions::read_record(where.data / "user" / done_file, record_limit), where.old_root);
        }

        bool owns_work(const places& where)
        {
            const auto work = where.top / work_folder;
            return plain_directory(work) &&
                versions::read_record(work / owner_name, record_limit) == encode_request(where.old_root);
        }

        // Only the move's own folder, and only when nothing inside it is linked.
        void remove_work(const places& where)
        {
            if (!owns_work(where)) return;
            const auto work = where.top / work_folder;
            std::error_code error;
            for (fs::recursive_directory_iterator it(work, error), end; !error && it != end; it.increment(error))
                if (!versions::plain_path(it->path())) return;
            if (!error) fs::remove_all(work, error);
            if (error) utils::logger::write("move to show-pc: could not remove {}: {}",
                                            utils::string::path_to_utf8(work), error.message());
        }

        // An interrupted move: finish one that already published the folder with this launcher's
        // request but not show-pc.exe; otherwise discard the leftovers.
        bool recover(const places& where)
        {
            if (!owns_work(where)) return false;
            const auto cleanup = utils::finally([&] { remove_work(where); });
            const auto work = where.top / work_folder;
            const auto staged = work / "tree" / brand::move_entry_executable;
            if (path_present(where.exe) || !plain_directory(where.data) ||
                versions::read_record(where.data / "user" / request_file, record_limit) != encode_request(where.old_root))
                return false;
            const auto receipt = trust::load(where);
            // Release the staged executable's pin for the rename. finish() verifies it again at its
            // final path, holding that pin through CreateProcessW.
            if (!receipt || !trust::verify(staged, where.data, *receipt))
            {
                utils::logger::write("move to show-pc: interrupted move could not be verified");
                return true;
            }
            if (versions::plain_path(where.exe, true) && move_path(staged, where.exe))
                utils::logger::write("move to show-pc: finished placing {}", utils::string::path_to_utf8(where.exe));
            return false;
        }

        std::optional<std::string> fetch_small(const std::string& url, std::uint64_t limit)
        {
            std::string body;
            const auto result = utils::http::get_data_stream(url, {}, {}, {},
                [&](const char* bytes, std::size_t size)
                {
                    if (size > limit - body.size()) return false;
                    body.append(bytes, size);
                    return true;
                }, [] { return stopping_.load(); }, 20, 0);
            if (!result || result->code != CURLE_OK || result->response_code != 200) return {};
            return body;
        }

        std::string zip_name(std::string_view version)
        {
            return brand::move_archive_stem(version) + ".zip";
        }

        std::optional<release> fetch_release(const channel selected, std::string& error, bool& found_none)
        {
            const auto outcome = release_source::resolve_move(selected, {zip_name("{version}"), sums_name, manifest_name});
            error = outcome.error;
            found_none = !outcome.chosen;
            if (!outcome.chosen) return {};
            const auto& chosen = *outcome.chosen;
            if (!versions::valid_version(chosen.version) || release_channel::tag_version(chosen.tag) != chosen.version)
            {
                error = "The show-pc launcher release does not have a supported version tag.";
                return {};
            }
            release latest{};
            latest.version = chosen.version;
            latest.tag = chosen.tag;
            latest.prerelease = chosen.prerelease;
            latest.zip = zip_name(latest.version);
            for (const auto& asset : chosen.assets)
            {
                if (!release_source::allowed_move_download_url(asset.url)) continue;
                if (asset.name != latest.zip && asset.name != sums_name && asset.name != manifest_name) continue;
                const auto url = release_source::file_url(brand::move_repository, chosen, asset.name);
                if (!release_source::allowed_move_download_url(url)) continue;
                if (asset.name == latest.zip && asset.size)
                {
                    latest.zip_url = url;
                    latest.size = asset.size;
                }
                else if (asset.name == sums_name)
                    latest.sums_url = url;
                else if (asset.name == manifest_name && asset.size && asset.size <= manifest_limit)
                {
                    latest.manifest_url = url;
                    latest.manifest_size = asset.size;
                }
            }
            if (latest.zip_url.empty() || latest.sums_url.empty() || latest.manifest_url.empty())
            {
                error = "The show-pc launcher release " + latest.version + " is missing its ZIP, manifest or SHA256SUMS.txt.";
                return {};
            }
            return latest;
        }

        struct entry_sink
        {
            std::ofstream stream;
            std::uint64_t remaining;
            utils::cryptography::sha256::stream* digest{};
            std::string* inventory{};
        };

        size_t write_entry(void* opaque, mz_uint64, const void* data, size_t size)
        {
            auto& sink = *static_cast<entry_sink*>(opaque);
            if (size > sink.remaining || stopping_) return 0;
            sink.stream.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            if (!sink.stream) return 0;
            if (sink.digest) sink.digest->update(data, size);
            if (sink.inventory) sink.inventory->append(static_cast<const char*>(data), size);
            sink.remaining -= size;
            return size;
        }

        struct zip_archive
        {
            FILE* file{};
            mz_zip_archive zip{};
            bool opened{};

            ~zip_archive()
            {
                if (opened) mz_zip_reader_end(&zip);
                if (file) fclose(file);
            }
        };

        std::string extract(const fs::path& zip_path, const fs::path& tree, const release& chosen,
                            const places& where, std::string_view zip_sha256, std::uint64_t& expanded,
                            trust::receipt& verified)
        {
            std::error_code error;
            const auto pinned = paths::inspect(zip_path, false, true);
            if (pinned.length != chosen.size || paths::sha256(pinned) != zip_sha256)
                return "The show-pc launcher ZIP does not match its SHA-256.";
            zip_archive archive;
            if (_wfopen_s(&archive.file, zip_path.c_str(), L"rb") != 0 || !archive.file)
                return "Could not open the show-pc launcher ZIP.";
            archive.opened = mz_zip_reader_init_cfile(&archive.zip, archive.file, pinned.length, 0);
            if (!archive.opened) return "The show-pc launcher download is not a valid ZIP.";
            std::vector<zip_item> items;
            const auto count = mz_zip_reader_get_num_files(&archive.zip);
            items.reserve(count);
            for (mz_uint index = 0; index < count; ++index)
            {
                mz_zip_archive_file_stat info{};
                if (!mz_zip_reader_file_stat(&archive.zip, index, &info))
                    return "The show-pc launcher ZIP has a damaged entry.";
                const std::string name(info.m_filename);
                if (mz_zip_reader_get_filename(&archive.zip, index, nullptr, 0) != name.size() + 1)
                    return "The show-pc launcher ZIP has an invalid entry name.";
                items.push_back({name, info.m_is_directory != 0, info.m_uncomp_size, info.m_version_made_by,
                                 info.m_external_attr});
            }
            const auto plan = plan_extraction(items, chosen.version, where.data_name);
            if (!plan) return plan.error;
            expanded = plan.expanded;
            const auto available = fs::space(where.top, error).available;
            if (error || !versioned_update_files::has_space(available, 0, plan.expanded))
                return "There is not enough disk space beside this launcher for the show-pc launcher.";
            const auto inventory_target = where.data_name + "/versions/" + chosen.version + "/version.txt";
            std::string inventory;
            utils::cryptography::sha256::stream entry_digest;
            std::uint64_t entry_size{};
            for (const auto& file : plan.files)
            {
                if (stopping_) return "The move was cancelled.";
                const auto is_entry = file.target == brand::move_entry_executable;
                const auto is_inventory = file.target == inventory_target;
                if (is_inventory && file.size > trust::inventory_limit)
                    return "The show-pc launcher ZIP has no matching sealed version inventory.";
                const auto target = tree / utils::string::utf8_to_path(file.target);
                fs::create_directories(target.parent_path(), error);
                if (error || !versions::plain_path(target, true) || path_present(target))
                    return "Could not create " + file.target + " for the show-pc launcher.";
                entry_sink output{std::ofstream(target, std::ios::binary), file.size,
                                  is_entry ? &entry_digest : nullptr, is_inventory ? &inventory : nullptr};
                if (!output.stream ||
                    !mz_zip_reader_extract_to_callback(&archive.zip, static_cast<mz_uint>(file.item), write_entry, &output, 0) ||
                    output.remaining || !output.stream.flush())
                    return "Could not extract " + file.target + " from the show-pc launcher ZIP.";
                if (is_entry) entry_size = file.size;
            }
            if (!entry_size || !trust::parse_inventory(inventory, chosen.version))
                return "The show-pc launcher ZIP has no matching sealed version inventory.";
            verified = {chosen.version, entry_digest.finish_hex(), versions::sha256(inventory), entry_size};
            return {};
        }

        // Steps 3 to 5. "exists" when a show-pc.exe or show-pc folder turned up meanwhile.
        std::string run_move(const release& chosen)
        {
            const auto where = locate();
            const auto work = where.top / work_folder;
            recover(where);
            if (present(where) != presence::none) return "exists";
            if (path_present(work))
                return "The folder .show-pc-move already exists beside this launcher. Move it out of the way to try again.";
            const auto receipt = fetch_small(chosen.manifest_url, chosen.manifest_size);
            if (!receipt || receipt->size() != chosen.manifest_size) return "Could not download the show-pc launcher's release manifest.";
            std::string parse_error;
            const auto manifest = parts::parse(*receipt, parse_error);
            if (!manifest) return "The show-pc launcher's release manifest is invalid. " + parse_error;
            if (auto error = receipt_error(*manifest, chosen.version, chosen.prerelease, chosen.zip, chosen.size); !error.empty())
                return error;
            const auto sums = fetch_small(chosen.sums_url, manifest_limit);
            if (!sums) return "Could not download the show-pc launcher's SHA256SUMS.txt.";
            const auto sha256 = expected_sha256(*sums, chosen.zip);
            if (sha256.empty() || manifest->files.front().sha256 != sha256)
                return "The show-pc launcher's SHA256SUMS.txt does not match its release manifest.";

            std::error_code error;
            const auto available = fs::space(where.top, error).available;
            // Schema 1 has no expansion field: assume three times the ZIP until the ZIP itself says.
            if (error || !versioned_update_files::has_space(available, chosen.size, chosen.size * 3))
                return "There is not enough disk space beside this launcher for the show-pc launcher.";
            if (path_present(work) || !versions::plain_path(work, true) || !fs::create_directory(work, error) || error)
                return "Could not create a folder beside this launcher for the show-pc launcher.";
            if (!versions::write_record(work / owner_name, encode_request(where.old_root)))
            {
                fs::remove(work, error);
                return "Could not record ownership of the folder for the show-pc launcher.";
            }
            auto clean = utils::finally([&] { remove_work(where); });

            const auto zip = work / chosen.zip;
            std::string actual;
            const auto download_error = checked_download::download_file(chosen.zip_url, zip, chosen.size,
                [&](std::uint64_t done, std::uint64_t total)
                {
                    std::lock_guard lock(mutex_);
                    state_.done = done;
                    state_.total = total;
                }, [] { return stopping_.load(); }, actual);
            if (!download_error.empty()) return download_error == "cancelled" ? "The move was cancelled." : download_error;
            if (actual != sha256) return "The show-pc launcher ZIP does not match its SHA-256.";
            versions::fixture::kill_at(where.old_root, "M1-downloaded");
            {
                std::lock_guard lock(mutex_);
                state_.state = "extracting";
            }

            const auto tree = work / "tree";
            std::uint64_t expanded{};
            trust::receipt verified;
            if (auto failure = extract(zip, tree, chosen, where, sha256, expanded, verified); !failure.empty()) return failure;
            if (!trust::verify(tree / brand::move_entry_executable, tree / where.data_name, verified))
                return "Could not verify the extracted show-pc launcher against its release inventory.";
            const auto user = tree / where.data_name / "user";
            fs::create_directories(user, error);
            if (error || !versions::write_record(user / request_file, encode_request(where.old_root)))
                return "Could not write migrate-from.txt for the show-pc launcher.";
            versions::fixture::kill_at(where.old_root, "M2-extracted");

            if (present(where) != presence::none) return "exists";
            if (!trust::save(where, verified)) return "Could not save the verified show-pc launcher receipt.";
            if (!move_path(tree / where.data_name, where.data))
                return "Could not place the show-pc folder beside this launcher.";
            versions::fixture::kill_at(where.old_root, "M3-folder-placed");
            if (!move_path(tree / brand::move_entry_executable, where.exe))
            {
                move_path(where.data, tree / where.data_name);
                return "Could not place show-pc.exe beside this launcher.";
            }
            utils::logger::write("move to show-pc: placed {} {} ({} bytes, SHA-256 {})", chosen.version,
                                 utils::string::path_to_utf8(where.exe), expanded, sha256);
            return {};
        }

        bool start_show_pc(const places& where, unsigned long& pid)
        {
            auto command = show23::quote_process_argument(where.exe.native());
            if (utils::test_instance::active())
            {
                command += L" -portable -test-instance " + utils::string::convert(utils::test_instance::current().name);
#ifdef SHOW23_UPDATE_FIXTURE
                // The fixture checks read the show-pc page of this very start.
                const auto port = versions::fixture::setting("SHOW23_FIXTURE_MOVE_DEBUG_PORT");
                if (!port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == port.npos)
                    command += L" --remote-debugging-port " + utils::string::convert(port);
#endif
            }
            for (const DWORD flags : {static_cast<DWORD>(CREATE_BREAKAWAY_FROM_JOB), DWORD{0}})
            {
                STARTUPINFOW startup{};
                startup.cb = sizeof(startup);
                PROCESS_INFORMATION process{};
                auto buffer = command;
                if (CreateProcessW(where.exe.c_str(), buffer.data(), nullptr, nullptr, FALSE, flags, nullptr,
                                   where.top.c_str(), &startup, &process))
                {
                    pid = process.dwProcessId;
                    CloseHandle(process.hThread);
                    CloseHandle(process.hProcess);
                    return true;
                }
            }
            return false;
        }

        // Once a run: an interrupted move's leftovers, before the card says what is beside.
        void recover_leftovers()
        {
            static std::once_flag once;
            std::call_once(once, []
            {
                try { if (recover(locate())) state_.verification_failed = true; }
                catch (const std::exception& error) { utils::logger::write("move to show-pc: {}", error.what()); }
            });
        }

        rapidjson::Value text(const std::string& value, rapidjson::Document::AllocatorType& allocator)
        {
            return rapidjson::Value(value.data(), static_cast<rapidjson::SizeType>(value.size()), allocator);
        }
    }

    places locate()
    {
        places where;
        where.old_root = utils::properties::get_appdata_path();
        where.top = utils::properties::get_portable_root().parent_path();
        where.data_name = std::string(brand::move_root) + utils::test_instance::suffix();
        where.data = where.top / where.data_name;
        where.exe = where.top / brand::move_entry_executable;
        return where;
    }

    bool eligible()
    {
        return (versioned_start::layout() || utils::test_instance::active()) && versioned_start::unlocked();
    }

    void check()
    {
        if (!eligible() || offline()) return;
        std::lock_guard lock(mutex_);
        if (stopping_ || state_.working || state_.state == "started") return;
        const auto where = locate();
        if (recover(where)) state_.verification_failed = true;
        if (present(where) != presence::none) return;
        state_.verification_failed = false;
        state_.state = "checking";
        queue_locked([]
        {
            std::string error;
            bool none{};
            std::optional<release> latest;
            try { latest = fetch_release(release_source::current_channel(), error, none); }
            catch (const std::exception&) { error = "Could not look for the show-pc launcher."; }
            std::lock_guard done(mutex_);
            state_.working = false;
            state_.latest = std::move(latest);
            state_.error = state_.latest ? std::string{} : error;
            state_.state = state_.latest ? "available" : none ? "unavailable" : "check-failed";
        });
    }

    const char* start(const busy_check& busy)
    {
        if (!eligible()) return "unavailable";
        if (offline()) return "offline";
        std::lock_guard lock(mutex_);
        if (stopping_ || state_.working) return "moving";
        if (present(locate()) != presence::none) return "exists";
        if (!state_.latest || (state_.state != "available" && state_.state != "failed")) return "unavailable";
        if (const auto reason = busy ? busy() : nullptr) return reason;
        state_.state = "downloading";
        state_.done = 0;
        state_.total = state_.latest->size;
        state_.error.clear();
        queue_locked([chosen = *state_.latest]
        {
            std::string error;
            try { error = run_move(chosen); }
            catch (const std::exception& failure) { error = std::string("Could not move to the show-pc launcher: ") + failure.what(); }
            if (!error.empty()) utils::logger::write("move to show-pc {}: {}", chosen.version, error);
            std::lock_guard done(mutex_);
            state_.working = false;
            if (error.empty()) state_.state = "ready";
            else if (error == "exists") state_.state = "idle";
            else
            {
                state_.state = "failed";
                state_.error = std::move(error);
            }
        });
        return nullptr;
    }

    const char* finish(const busy_check& busy)
    {
        if (!eligible()) return "unavailable";
        std::lock_guard lock(mutex_);
        if (stopping_ || state_.working) return "moving";
        if (state_.state == "started") return "started";
        const auto where = locate();
        recover_leftovers();
        if (present(where) != presence::complete) return state_.verification_failed ? "unverified" : "missing";
        if (const auto reason = busy ? busy() : nullptr) return reason;
        const auto receipt = trust::load(where);
        const auto pins = receipt ? trust::verify(where.exe, where.data, *receipt) : std::nullopt;
        if (!pins || !trust::clear_entry_directory(where.exe))
        {
            state_.verification_failed = true;
            utils::logger::write("move to show-pc: the launcher beside this one could not be verified");
            return "unverified";
        }
        state_.verification_failed = false;
        const auto user = where.data / "user";
        if (!moved(where) && !path_present(user / request_file) && !path_present(user / done_file))
        {
            std::error_code error;
            fs::create_directories(user, error);
            if (error || !versions::write_record(user / request_file, encode_request(where.old_root))) return "write";
        }
        unsigned long pid{};
        if (!start_show_pc(where, pid))
        {
            utils::logger::write("move to show-pc: could not start {} ({})", utils::string::path_to_utf8(where.exe),
                                 GetLastError());
            return "start";
        }
        utils::logger::write("move to show-pc: started {} (process {}); closing", utils::string::path_to_utf8(where.exe), pid);
        state_.state = "started";
        state_.pid = pid;
        return nullptr;
    }

    void close_soon()
    {
        std::thread([]
        {
            std::this_thread::sleep_for(exit_deadline);
            utils::logger::write("move to show-pc: the launcher did not close in time; ending it");
            TerminateProcess(GetCurrentProcess(), 0);
        }).detach();
    }

    void write_status(rapidjson::Value& out, rapidjson::Document::AllocatorType& allocator)
    {
        const auto where = locate();
        const auto here = eligible();
        std::lock_guard lock(mutex_);
        if (here && !state_.working) recover_leftovers();
        const auto found = here ? present(where) : presence::none;
        const auto done = here && found == presence::complete && moved(where);
        std::string state = state_.state;
        if (!here) state = "unavailable";
        else if (state == "started" || state_.working) {}
        else if (state_.verification_failed) state = found == presence::none ? "idle" : "unverified";
        else if (done) state = "moved";
        else if (found == presence::complete) { if (state != "ready") state = "present"; }
        else if (found == presence::partial) state = "partial";
        else if (state == "ready") state = "idle";
        out.SetObject();
        const auto add = [&](const char* key, const std::string& value)
            { out.AddMember(rapidjson::StringRef(key), text(value, allocator), allocator); };
        out.AddMember("eligible", here, allocator);
        out.AddMember("offline", offline(), allocator);
        add("state", state);
        add("version", state_.latest ? state_.latest->version : std::string{});
        out.AddMember("size", state_.latest ? state_.latest->size : std::uint64_t{0}, allocator);
        out.AddMember("done", state_.done, allocator);
        out.AddMember("total", state_.total, allocator);
        add("error", state_.error);
        add("top", utils::string::path_to_utf8(where.top));
        add("exe", utils::string::path_to_utf8(where.exe));
        add("folder", utils::string::path_to_utf8(where.data));
        add("source", utils::string::path_to_utf8(where.old_root));
        out.AddMember("requested", path_present(where.data / "user" / request_file), allocator);
        out.AddMember("pid", static_cast<std::uint64_t>(state_.pid), allocator);
    }

    bool note_moved()
    {
        if (!eligible()) return false;
        const auto where = locate();
        if (!moved(where)) return false;
        if (utils::properties::load(property_keys::AUTO_SHORTCUTS) != "false")
        {
            utils::properties::store(property_keys::AUTO_SHORTCUTS, "false");
            utils::logger::write("move to show-pc: the show-pc launcher imported this launcher; automatic shortcuts are off");
        }
        return true;
    }

    void stop()
    {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            pending_ = {};
        }
        work_ready_.notify_one();
        if (worker_.joinable()) worker_.join();
    }
}
