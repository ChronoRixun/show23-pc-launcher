"""Run launcher feature checks against a disposable, off-screen fixture."""

import argparse
import contextlib
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import time
import traceback
import uuid

from launcher_cdp import LOOPBACK, session


ROOT = Path(__file__).resolve().parents[2]
NATIVE = Path(__file__).with_name("native")
RELEASE = ROOT / "build/bin/x64/Release"
CEF = ROOT / "build/runtime/x64/Release/cef"


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def stage_bundle(data):
    version = (ROOT / "tools/release-version.txt").read_text().strip()
    emulator = {name: b"Synthetic fixture\n" for name in (
        "MANIFEST.tsv", "bbport.ini", "input.ini", "prep/prepare.py",
        "prep/link_modules.py", "prep/link_libc.py", "prep/content_profile.py")}
    script = (NATIVE / "dummy_server.py").read_bytes()
    emulator.update({"bb-probe.exe": (RELEASE / "dummy-engine.exe").read_bytes(), "prepare.py": script})
    base = Path(sys.base_prefix)
    server = {name: b"Synthetic fixture\n" for name in (
        "roster_decode.py", "manual_mode.py", "card_import.py", "tables/ol-messages.csv", "replies/fixture.txt")}
    server.update({"olserver.py": script, "python/python.exe": (base / "python.exe").read_bytes()})
    for pattern in ("python3*.dll", "vcruntime140*.dll"):
        for path in base.glob(pattern):
            server[f"python/{path.name}"] = path.read_bytes()
    abi = f"{sys.version_info.major}{sys.version_info.minor}"
    server[f"python/python{abi}._pth"] = f"{base / 'Lib'}\n{base / 'DLLs'}\n".encode("utf-8")
    layouts = {
        "emulator": ("emulator", emulator),
        "server": ("server", server),
        "profile": ("tools/profile", {"defaults.txt": b"Synthetic fixture\n"}),
    }
    for part, (directory, files) in layouts.items():
        manifest = {
            "schema": 1, "part": part, "version": version, "channel": "beta" if "-" in version else "stable",
            "min_launcher": "0.2.0",
            "files": [{"path": name, "size": len(payload), "sha256": hashlib.sha256(payload).hexdigest()}
                      for name, payload in sorted(files.items())],
            "compatibility": {other: "*" for other in ("launcher", *layouts) if other != part},
        }
        for name, payload in files.items():
            write(data / "runtime" / version / directory / name, payload)
        write(data / "manifests" / version / f"{part}.json", json.dumps(manifest).encode("ascii"))
    write(data / "manifests/runtime.txt", (version + "\n").encode("ascii"))


def available_ports():
    with contextlib.ExitStack() as stack:
        ports = []
        for _ in range(3):
            sock = stack.enter_context(socket.socket())
            sock.bind((LOOPBACK, 0))
            ports.append(sock.getsockname()[1])
        return ports


def visible_windows(pid):
    user32 = ctypes.WinDLL("user32")
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    user32.IsWindowVisible.argtypes = (wintypes.HWND,)
    user32.GetWindowRect.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.RECT))
    user32.GetForegroundWindow.restype = wintypes.HWND
    user32.EnumWindows.argtypes = (callback_type, wintypes.LPARAM)
    foreground = user32.GetForegroundWindow()
    found = []

    @callback_type
    def visit(window, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value != pid:
            return True
        bounds = wintypes.RECT()
        on_screen = (user32.IsWindowVisible(window) and user32.GetWindowRect(window, ctypes.byref(bounds))
                     and bounds.right > bounds.left and bounds.bottom > bounds.top)
        if window == foreground or on_screen:
            found.append(window)
        return True

    user32.EnumWindows(visit, 0)
    return found


def test_mutex(name):
    kernel = ctypes.WinDLL("kernel32")
    kernel.OpenMutexW.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR)
    kernel.OpenMutexW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    handle = kernel.OpenMutexW(0x100000, False, name)
    if handle:
        kernel.CloseHandle(handle)
    return bool(handle)


class Report:
    def __init__(self, root):
        self.root = root
        self.rows = []

    def check(self, name, check):
        path = self.root / (name + ".json")
        try:
            details = check()
            status = "pass"
        except Exception as error:
            details = {"error": str(error) or type(error).__name__, "traceback": traceback.format_exc()}
            status = "fail"
        path.write_text(json.dumps(details, indent=2) + "\n", encoding="utf-8")
        self.rows.append((name, status, str(path)))

    def finish(self):
        for name, status, path in [("Feature", "Result", "Evidence file"), *self.rows]:
            print(f"{name:28} {status:8} {path}")
        return int(any(status != "pass" for _, status, _ in self.rows))


def expect(value, wanted):
    assert value == wanted, f"Expected {wanted!r}, got {value!r}"
    return value


def run(out):
    work = out / f"run-{uuid.uuid4().hex[:12]}"
    work.mkdir()
    name = work.name
    report = Report(work)
    top = work / "launcher"
    top.mkdir()
    exe = top / "show23-pc.exe"
    data = top / f"show23-pc-test-{name.lower()}"
    install = data / "fixture-install"
    engine_log = work / "engine.json"
    temp = work / "temp"
    temp.mkdir()
    shutil.copyfile(RELEASE / exe.name, exe)
    shutil.copytree(CEF, data / "data/cef/release")
    shutil.copytree(ROOT / "src/launcher-ui", data / "data/launcher-ui")
    stage_bundle(data / "fixture-bundle")
    port, first, second = available_ports()
    env = {key: value for key, value in os.environ.items() if not key.upper().startswith("SHOW23_FIXTURE_")}
    env.update(TEMP=str(temp), TMP=str(temp), SHOW23_FIXTURE_ENGINE_OUTPUT=str(engine_log),
               SHOW23_FIXTURE_SERVER_PORTS=f"{first},{second}")

    def dry_run(game, folder, *, test=True):
        flags = ["-portable", "-test-instance", name] if test else []
        result = subprocess.run([exe, "-dry-run-play", game, folder, *flags],
                                capture_output=True, env=env, timeout=15)
        assert result.returncode == 0, result.stderr.decode("utf-8", errors="replace")
        return json.loads(result.stdout)

    def show23_dry_run():
        folder = work / "Uncreated Show 23 install"
        plan = dry_run("show23", folder, test=False)
        assert Path(plan["executable"]).name == "bb-probe.exe"
        assert "<cache-key>" in plan["arguments"][0]
        assert plan["environment"]["BB_USER_NAME"] == "Player"
        assert not folder.exists()
        assert not (top / "show23-pc").exists()
        return plan

    report.check("show23-dry-run", show23_dry_run)

    def dummy_engine_exit():
        guest = work / "guest args.txt"
        guest_text = 'fixture argument\n"quoted value"\né\n'
        guest.write_bytes(guest_text.encode("utf-8"))
        trace = work / "stand-in-exit.json"
        process = subprocess.run([RELEASE / "dummy-engine.exe", "--output", trace, "--guest-args", guest, "--exit-code", "19"],
                                 env=env, creationflags=subprocess.CREATE_NO_WINDOW, timeout=10)
        expect(process.returncode, 19)
        recorded = json.loads(trace.read_bytes())
        expect(recorded["guestArguments"], guest_text)
        return {"exitCode": process.returncode, "trace": recorded}

    report.check("dummy-engine-exit", dummy_engine_exit)
    try:
        with session(name, port, exe, env) as launcher:
            def isolation():
                # CDP can attach before OnLoadEnd adds the fixture tile.
                deadline = time.monotonic() + 5
                while True:
                    label = launcher.evaluate("document.getElementById('fixture')?.textContent")
                    if label is not None or time.monotonic() >= deadline:
                        break
                    time.sleep(0.1)
                expect(label, "Fixture")
                span = launcher.evaluate("({width: innerWidth, height: innerHeight})")
                shot = work / "page.png"
                launcher.screenshot(shot)
                with shot.open("rb") as stream:
                    signature = stream.read(24)
                assert signature[:8] == b"\x89PNG\r\n\x1a\n"
                width, height = struct.unpack("!II", signature[16:])
                assert width >= 960 and height >= 600, (width, height)
                assert launcher.command("get-settings")["offline"] is True
                assert launcher.command("get-settings")["portable"] is True
                launcher.command("show")
                expect(launcher.command("is-maximized"), False)
                expect(launcher.command("use-this-copy"), {"desktop": False, "startMenu": False})
                windows = visible_windows(launcher.pid)
                assert not windows, windows
                mutex = f"show23-pc-test-{name}"
                assert test_mutex(mutex), mutex
                assert not (top / "show23-pc").exists()
                return {"instance": name, "mutex": mutex, "viewport": span,
                        "pageCapture": [width, height], "visibleOrForegroundWindows": windows}

            def setup():
                before = launcher.command("get-fixture")
                assert not before["setUp"], before
                expect(launcher.command("setup-fixture", {"kind": "folder", "install": str(install)}), {"busy": True})
                setup_state = launcher.wait_command("get-fixture-setup", lambda state: not state["busy"])
                assert setup_state["stages"]["finish"]["state"] == "done", setup_state
                state = launcher.wait_command("get-fixture", lambda state: not state["checkingRuntime"])
                assert state["ready"] and state["setUp"], state
                record = json.loads((install / "data/games/TEST00000/game.json").read_bytes())
                assert record["title_id"] == "TEST00000", record
                return {"setup": setup_state, "game": state, "record": record}

            def fixture_dry_run():
                plan = dry_run("fixture", install)
                assert "TEST00000" in plan["arguments"][0]
                assert Path(plan["workingDirectory"]).parent.name == plan["executable"].split("\\")[-3]
                hidden = subprocess.run([exe, "-dry-run-play", "fixture", install], env=env,
                                        capture_output=True, timeout=15)
                assert hidden.returncode == 2 and not hidden.stdout
                return plan

            def play_start():
                expect(launcher.command("play-fixture", {"playerName": "Fixture Player"}), True)
                phase = launcher.wait_command("get-fixture-play", lambda state: state["phase"] in ("playing", "idle"))
                assert phase["phase"] == "playing", phase
                launcher.wait_command("get-fixture-play", lambda state: engine_log.exists())
                trace = json.loads(engine_log.read_bytes())
                assert Path(trace["argv"][0]).name == "bb-probe.exe", trace
                assert trace["argv"][2] == "--content-profile" and trace["environment"]["BB_USER_NAME"] == "Fixture Player", trace
                assert "TEST00000" in trace["argv"][1], trace
                assert not visible_windows(trace["pid"])
                return {"state": phase, "trace": trace}

            def busy():
                setup_state = launcher.command("setup-fixture", {"kind": "folder"})
                assert setup_state["stages"]["check"]["findings"][0]["id"] == "check.busy", setup_state
                return {"setup": setup_state, "play": expect(launcher.command("play-fixture"), False),
                        "verify": expect(launcher.command("verify-fixture"), False),
                        "repair": expect(launcher.command("repair-fixture-runtime"), False)}

            def play_stop():
                expect(launcher.command("stop-fixture-play"), True)
                state = launcher.wait_command("get-fixture-play", lambda state: state["phase"] == "idle")
                assert state["result"] == "stopped", state
                for server_port in (first, second):
                    with socket.socket() as sock:
                        sock.settimeout(1)
                        assert sock.connect_ex((LOOPBACK, server_port)) != 0
                return state

            def verify():
                def verification():
                    expect(launcher.command("verify-fixture"), True)
                    return launcher.wait_command("get-fixture-verify", lambda state: not state["busy"])
                intact = verification()
                assert intact["message"].startswith("Verified "), intact
                assert [row["state"] for row in intact["findings"]] == ["passed"], intact
                source = install / "data/games/TEST00000/base/eboot.bin"
                source.write_bytes(b"Damaged fixture\n")
                damaged = verification()
                assert [row["state"] for row in damaged["findings"]] == ["failed"], damaged
                return {"intact": intact, "damaged": damaged}

            def show23_no_game():
                state = launcher.command("get-show23")
                assert not state["setUp"] and state["folder"] == "", state
                setup_state = launcher.command("setup-show23", {"kind": "invalid"})
                assert setup_state["stages"]["check"]["findings"][0]["id"] == "check.selection", setup_state
                expect(launcher.command("play-show23"), True)
                play = launcher.wait_command("get-play", lambda state: state["phase"] == "idle")
                assert play["result"] == "paths", play
                expect(launcher.command("verify-show23"), True)
                verify_state = launcher.wait_command("get-verify", lambda state: not state["busy"])
                assert verify_state["findings"] == [], verify_state
                diagnostics = launcher.command("get-support-diagnostics")
                assert diagnostics, diagnostics
                return {"setup": setup_state, "play": play, "verify": verify_state,
                        "diagnosticsFields": sorted(diagnostics)}

            def show23_offline_commands():
                cards = launcher.command("get-card-import")
                expect(cards["blocked"], "offline")
                expect(launcher.command("start-card-import"), "offline")
                mods = launcher.command("get-mods", {"game": "show23"})
                expect(mods, {"installed": False, "running": False, "mods": []})
                expect(launcher.command("browse-file"), None)
                expect(launcher.command("browse-folder"), None)
                expect(launcher.command("copy-to-clipboard", {"text": "Fixture diagnostics"}), {"success": False})
                expect(launcher.command("check-parts"), False)
                expect(launcher.command("start-launcher-update"), False)
                expect(launcher.command("save-setting", {"key": "playerName", "value": "Fixture Player"}), True)
                settings = launcher.command("get-settings")
                expect(settings["playerName"], "Fixture Player")
                return {"cards": cards, "mods": mods, "settings": settings}

            def move_offline():
                # A test instance is offline: the move to the show-pc launcher never asks a feed or starts.
                status = launcher.command("get-move-to-show-pc")
                assert status["eligible"] and status["offline"] and status["state"] == "idle", status
                expect(Path(status["folder"]), top / f"show-pc-test-{name.lower()}")
                expect(Path(status["source"]), data)
                expect(launcher.command("check-move-to-show-pc")["state"], "idle")
                expect(launcher.command("start-move-to-show-pc"), {"started": False, "blocked": "offline"})
                expect(launcher.command("finish-move-to-show-pc"), {"started": False, "blocked": "missing"})
                assert launcher.evaluate("document.getElementById('move-card').hidden") is True
                assert not (top / f"show-pc-test-{name.lower()}").exists() and not (top / "show-pc.exe").exists()
                return status

            for feature, check in (
                ("test-instance-and-page", isolation), ("move-offline", move_offline),
                ("fixture-setup", setup), ("fixture-dry-run", fixture_dry_run),
                ("fixture-play-start", play_start), ("fixture-commands-busy", busy),
                ("fixture-play-stop", play_stop), ("fixture-verify-files", verify), ("show23-without-game", show23_no_game),
                ("show23-offline-commands", show23_offline_commands),
            ):
                report.check(feature, check)
    except Exception as error:
        def startup_failure():
            log = data / "test-error.txt"
            raise RuntimeError(f"{error} {log.read_text(errors='replace') if log.is_file() else ''}") from error
        report.check("launcher-session", startup_failure)
    return report.finish()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / "build/feature-checks")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(exist_ok=True, parents=True)
    return run(out)


if __name__ == "__main__":
    sys.exit(main())
