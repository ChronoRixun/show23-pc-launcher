# Launcher design

The desktop interface and update model follow the companion project's [launcher design](https://github.com/ChronoRixun/show23-pc/blob/main/docs/launcher.md), [builder design](https://github.com/ChronoRixun/show23-pc/blob/main/builder/README.md) and [architecture](https://github.com/ChronoRixun/show23-pc/blob/main/docs/architecture.md).

| File | Role |
| --- | --- |
| [setup_run.cpp](../src/launcher/show23/setup_run.cpp) | Setup stages and publication order |
| [setup_verification.cpp](../src/launcher/show23/setup_verification.cpp) | Read-only checks shared by setup and Verify Files |
| [game_record.cpp](../src/launcher/show23/game_record.cpp) | Saved game paths and startup readiness |
| [part_manifest.hpp](../src/launcher/updater/part_manifest.hpp) | Part manifest and install admission |
| [part_store.cpp](../src/launcher/updater/part_store.cpp) | Active runtime metadata, Ready state and Verify Files |
| [release-manifest.md](release-manifest.md) | Release assets, compatibility rules and install records |

Setup uses verified unpacked folders in place. The install folder contains launcher files, including `data/games/CUSA35521/game.json`. Setup writes the game record before `manifests/game-ready.txt`, then remembers the install folder. Startup checks that the marker and record are valid and that each recorded executable still exists at the saved size. Verify Files rechecks both folders and checks any installed runtime against its manifests. The bundled runtime can be staged again if its installed files fail verification. Download-based runtime installation is pending. Mods handles local pack folders and their enabled state. Pack schema validation and loading belong to the runtime.


## Package setup

Package setup extracts into a uniquely named staging folder beneath the selected install's game directory. After the same folder verification used for an in-place install, it moves the verified base and optional update into the game directory, writes a record with mode "installed", and publishes the ready marker last. The previous installed copy is moved aside during publication and the launcher rolls it back if publication fails. The Home removal action applies only to an installed copy and keeps the original packages, profiles, logs and other launcher data.

Choosing a player-supplied unpacker is a trust decision. Before running it, the launcher shows the full path and asks for consent to run the executable with the player's permissions. Consent is remembered for that path and SHA-256. A bundled program uses the release's trust and needs no separate consent. The job controls process lifetime, and the launcher validates the extraction result and checks for direct sibling writes. This is not a filesystem sandbox.

The supplied program takes precedence over a bundled program. For portable releases, put unpacker/orbis-unpkg.exe or unpacker/ps4-pkg-tool.exe in the show23-pc data directory beside the launcher executable. For installed mode, put it in %LOCALAPPDATA%/show23-pc/unpacker. If both are bundled, the launcher tries orbis-unpkg.exe first.


## Play and the bundled runtime

The playable portable release ships the runtime under the launcher's portable data root. The launcher verifies the bundle, stages only manifest-listed runtime files into the chosen install, and activates the version through manifests/runtime.txt after verification. A verified active runtime takes precedence. Setup's data directory stays outside publication. Release discovery for runtime parts is separate from this bundled installation.

Setup and Play can stage the native runtime in a fresh install. Verify Files and Home status report a damaged runtime without changing it. Repair is a deliberate same-version replacement from the verified bundle. GUI and Windows command-line Play hold the same shared lease. Staging and Repair use the exclusive lease.

Play rechecks the active runtime. The embedded interpreter prepares and verifies the boot and content cache under `data/engine-cache/CUSA35521` from the recorded 1.00 base. The game uses `data/profiles/default/engine` for its settings and saves. If needed, the server generates the local CA. After the server opens both loopback listeners, Play starts the native engine from its component directory. The engine exiting, Stop, or confirmed launcher close ends the server job. The optional 1.21 update is used by the local server for card art.

Fresh setup records the initial server version in `manifests/server-state-version.txt`. It refuses an existing server state file. The launcher updater changes its own version folder independently of the selected runtime. Runtime activation holds the exclusive lease and Play activity lock, publishes the verified new slot and its predecessor record, and replaces `runtime.txt` last. Before that replacement, the preceding slot continues to work. Retrying can reuse matching inactive files.

Play raises the server floor before starting a newer server. Manual Play records it before handing off to the timed session. Runtime restoration, Play, card import and Repair enforce this floor. Runtime activation and restoration write only runtime files and manifests. Standalone server executables still need their own check of the state file's writer version.


## Moving to the show-pc launcher

Release 0.3.0 offers players a move to the show-pc launcher ([launcher_move.hpp](../src/launcher/updater/launcher_move.hpp)). Nothing changes until the player presses the button on the Home card.

- The card appears when the show-pc launcher's repository has a release on this launcher's update channel, or when a show-pc launcher is already beside this one. Offline mode never looks for one.
- The move is refused while Play, card import, Setup, Verify Files, a runtime check or change, or a launcher update download is active.
- The release's `launcher.json`, `SHA256SUMS.txt` and portable ZIP are checked as this launcher checks its own updates. Downloads are allowed only from that one repository's release files.
- The bridge records the downloaded package's entry executable hash and sealed slot inventory hash in a receipt protected by Windows for this user and installation. Fresh launches, Open, and interrupted-move recovery verify the entry executable and the complete slot against that receipt. The bridge holds the verified files open through process creation. An unverified copy can be moved aside to download a fresh one.
- The launcher extracts `show-pc.exe` and the `show-pc` folder into `.show-pc-move` beside `show23-pc.exe`, then moves them into place. An existing `show-pc.exe` or `show-pc` folder is never replaced. The staging folder has an ownership record with the absolute path of the old data folder. The launcher leaves a pre-existing staging folder alone unless that record matches. At the next start it cleans up an interrupted move it owns, or finishes placing the executable if the new data folder is already in place.
- `show-pc\user\migrate-from.txt` names this launcher's data folder: the portable `show23-pc` folder, or `%LOCALAPPDATA%\show23-pc` when not portable.
- The launcher starts `show-pc.exe` and closes, so its two named mutexes are gone within seconds; the show-pc import waits up to 60 seconds for them. A close that stalls ends the process after 40 seconds.
- When `show-pc\user\migrated.txt` records a finished import of this data folder, this launcher's next start sets `launcher-auto-shortcuts` to `false`.
- A test instance uses `show-pc-test-<name>` for the show-pc folder and passes its test-instance flags to `show-pc.exe`.

## Content-pack ZIP limits

An imported ZIP can contain up to 32,768 entries, expand to at most 4 GiB for one file and 16 GiB overall, and must leave 1 GiB free on the destination volume. The launcher checks those limits before extraction, checks the bytes and the reserve while writing, and removes a refused import's staging directory.
