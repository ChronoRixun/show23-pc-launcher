"""The bridge release (0.3.0 and its Beta builds) and the move to the show-pc launcher, end to end on a loopback feed.

    python -B tools/update_e2e_bridge.py --work build/update-e2e/bridge-<new> \\
        --bootstrap <fixture bootstrap of this tree> --bridge <fixture launcher of this tree (the bridge)> \\
        --old <0.2.8 fixture launcher> --old-bootstrap <0.2.8 fixture bootstrap> \\
        --old-zip <0.2.8 portable ZIP> \\
        --bridge-dist <folder with this tree's real bridge package> \\
        --show-pc-dist <folder with a real show-pc launcher package> \\
        --show-pc-exe <show-pc fixture launcher, unversioned> --show-pc-source <show-pc source tree of that build> \\
        --packager-028 <tools/package-versioned.py of 0.2.8> [--screenshots <folder>] [--cases B1,B2,...]

The old tree is the published 0.2.8 package with its launcher replaced by a gated fixture build of the
same tag; the bridge package is this tree's real bridge package with the same substitution; both are
resealed. The crash case uses the 0.2.8 fixture bootstrap. The browser cases use this tree's fixture
bootstrap to namespace both test-instance mutexes. The show-pc package for the import case uses the
show-pc fixture launcher as show-pc.exe and adds its browser and page. The bridge starts it as an
unversioned test instance and runs the real import. Test instances run off screen, skip shortcuts
and leave the registry alone. The 0.2.8 executables predate test instances, so their steps wait while
a real show23-pc launcher is open.
"""
import argparse
import contextlib
import ctypes
from ctypes import wintypes
import hashlib
import importlib.util
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import traceback
import uuid
from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile

SOURCE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SOURCE / "tools/dev"))
import check_features as features  # noqa: E402
import launcher_cdp  # noqa: E402

OLD = "0.2.8"
BRIDGE = (SOURCE / "tools/release-version.txt").read_text(encoding="ascii").strip()
BRIDGE_CHANNEL = "beta" if "-" in BRIDGE else "stable"
REPO = "ChronoRixun/show23-pc-launcher"
MOVE_REPO = "ChronoRixun/show-pc-launcher"
SLOT_EXE = "show23-pc-launcher.exe"
SCREENSHOTS = None
VOLATILE = ("show23-pc/data/logs/", "show23-pc/user/cef-data/", "show23-pc/versions/bootstrap.log",
            "show23-pc/fixture-", "show23-pc/launcher-test-")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            result.update(block)
    return result.hexdigest()


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def json_bytes(value):
    return (json.dumps(value, indent=2) + "\n").encode()


def tree_digest(root, skip=()):
    result = {}
    for path in sorted(root.rglob("*")):
        name = path.relative_to(root).as_posix()
        if any(name == item or name.startswith(item) for item in skip):
            continue
        result[name] = "directory" if path.is_dir() else file_digest(path)
    return result


def expect(value, wanted):
    assert value == wanted, f"Expected {wanted!r}, got {value!r}"
    return value


def release_manifest(version, filename, size, sha256, floor="0.2.0"):
    return {"schema": 1, "part": "launcher", "version": version, "channel": "beta" if "-" in version else "stable",
            "min_launcher": floor, "files": [{"path": filename, "size": size, "sha256": sha256}],
            "compatibility": {part: "*" for part in ("emulator", "server", "profile")}}


def reseal(version, files):
    channel = "beta" if "-" in version else "stable"
    body = f"show23-pc version 1\nversion {version}\nchannel {channel}\nbootstrap 1\n"
    body += "".join(f"file {digest(data)} {len(data)} {name}\n" for name, data in sorted(files.items())
                    if name != "version.txt")
    files["version.txt"] = (body + f"end {digest(body.encode())}\n").encode()
    return files


def gated(archive, version, fixture_exe):
    """The real package's slot with a gated fixture launcher in it, resealed; every other file as published."""
    stem = f"show23-pc-{version}-win64-native-portable/"
    prefix = f"{stem}show23-pc/versions/{version}/"
    with ZipFile(archive) as package:
        slot = {name[len(prefix):]: package.read(name) for name in package.namelist()
                if name.startswith(prefix) and not name.endswith("/")}
        outside = {name[len(stem):]: package.read(name) for name in package.namelist()
                   if name.startswith(stem) and not name.startswith(prefix) and not name.endswith("/")}
    exe = fixture_exe.read_bytes()
    assert b"SHOW23_FIXTURE_PORT" in exe and b"fixture-mode" in exe, f"{fixture_exe} is not a gated fixture build"
    slot[SLOT_EXE] = exe
    slot["manifests/launcher.json"] = json_bytes(release_manifest(version, SLOT_EXE, len(exe), digest(exe), version))
    return reseal(version, slot), outside


def gated_zip(archive, version, fixture_exe):
    slot, outside = gated(archive, version, fixture_exe)
    stem = f"show23-pc-{version}-win64-native-portable/"
    buffer = BytesIO()
    with ZipFile(buffer, "w", ZIP_DEFLATED, compresslevel=1) as package:
        for name, data in sorted(outside.items()):
            package.writestr(stem + name, data)
        for name, data in sorted(slot.items()):
            package.writestr(f"{stem}show23-pc/versions/{version}/{name}", data)
    return buffer.getvalue()


def release_assets(version, stem, zip_bytes):
    name = f"{stem}-{version}-win64-native-portable.zip"
    sha = digest(zip_bytes)
    return {name: zip_bytes, "launcher.json": json_bytes(release_manifest(version, name, len(zip_bytes), sha)),
            "SHA256SUMS.txt": f"{sha}  {name}\n".encode()}


class Feed:
    """GitHub's release API and downloads for both repositories, on loopback."""

    def __init__(self):
        self.releases = {}  # repo -> [(version, assets)]
        self.urls = {}      # repo -> download path prefix used in browser_download_url
        self.requests = []
        feed = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                feed.requests.append(self.path)
                contents = feed.answer(self.path, f"http://127.0.0.1:{self.server.server_port}")
                if contents is None:
                    self.send_error(404)
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(contents)))
                self.end_headers()
                with contextlib.suppress(ConnectionAbortedError, BrokenPipeError, ConnectionResetError):
                    self.wfile.write(contents)

        self.host = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.host.server_port
        self.thread = threading.Thread(target=self.host.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.host.shutdown()
        self.thread.join(timeout=5)
        self.host.server_close()

    def publish(self, repo, version, assets, url_repo=None):
        self.releases[repo] = [(version, assets)]
        self.urls[repo] = url_repo or repo

    def answer(self, path, origin):
        for repo, releases in self.releases.items():
            listing = f"/repos/{repo}/releases"
            if path in (listing + "?per_page=30", listing + "/latest"):
                body = [{"tag_name": "v" + version, "prerelease": "-" in version, "draft": False,
                         "assets": [{"name": leaf, "size": len(data),
                                     "browser_download_url": f"{origin}/{self.urls[repo]}/releases/download/v{version}/{leaf}"}
                                    for leaf, data in assets.items()]} for version, assets in releases]
                return json_bytes(body[0] if path.endswith("/latest") else body)
            for version, assets in releases:
                download = f"/{repo}/releases/download/v{version}/"
                if path.startswith(download) and path[len(download):] in assets:
                    return assets[path[len(download):]]
        return None

    def downloads(self, repo):
        return [path for path in self.requests if path.startswith(f"/{repo}/releases/download/")]


# ---- processes and named objects (only this run's own) ----

kernel = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
kernel.OpenProcess.restype = wintypes.HANDLE
kernel.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD))
kernel.TerminateProcess.argtypes = (wintypes.HANDLE, wintypes.UINT)
kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
kernel.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)


def processes_of(exe):
    """PIDs whose image is exactly `exe` (this run's disposable copies only)."""
    wanted = os.path.normcase(str(exe.resolve()))
    ids = (wintypes.DWORD * 4096)()
    used = wintypes.DWORD()
    psapi.EnumProcesses(ids, ctypes.sizeof(ids), ctypes.byref(used))
    found = []
    for pid in ids[:used.value // ctypes.sizeof(wintypes.DWORD)]:
        handle = kernel.OpenProcess(0x1000, False, pid)
        if not handle:
            continue
        try:
            size = wintypes.DWORD(32768)
            buffer = ctypes.create_unicode_buffer(size.value)
            if kernel.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)) and \
                    os.path.normcase(buffer.value) == wanted:
                found.append(pid)
        finally:
            kernel.CloseHandle(handle)
    return found


def end_processes(exe, root):
    assert root in exe.resolve().parents, exe
    for pid in processes_of(exe):
        handle = kernel.OpenProcess(0x0001 | 0x00100000, False, pid)
        if handle:
            kernel.TerminateProcess(handle, 1)
            kernel.WaitForSingleObject(handle, 5000)
            kernel.CloseHandle(handle)


USED_PORTS = set()


def fresh_ports(count):
    """Loopback ports never handed out before in this run: a port freed by one launcher's browser can come
    back from the system for the next one while the first still holds it."""
    ports = []
    while len(ports) < count:
        for port in features.available_ports():
            if port not in USED_PORTS and len(ports) < count:
                USED_PORTS.add(port)
                ports.append(port)
    return ports


def mutex_exists(name):
    return features.test_mutex(name)


def wait_for(condition, timeout, what, step=0.1):
    deadline = time.monotonic() + timeout
    while True:
        value = condition()
        if value:
            return value
        if time.monotonic() >= deadline:
            raise TimeoutError(f"Timed out after {timeout} s: {what}")
        time.sleep(step)


def wait_real_launcher_closed():
    # The 0.2.8 fixture launcher has no test instance and uses the real names while it runs.
    wait_for(lambda: not mutex_exists("show23-pc") and not mutex_exists("show23-pc-app"), 1800,
             "a real show23-pc launcher is open; the 0.2.8 step waits for it to close", step=5)


# ---- the trees ----

def stand_in_install(root, packager):
    """A Show 23 install as 0.2.8 leaves it after an in-place Setup (no game files: one stand-in eboot)."""
    import csv
    import runpy
    scratch, base, install = root / "inputs", root / "base", root / "install"
    engine, server = scratch / "engine", scratch / "server"
    payload = ("bb-probe.exe", "bbport.ini", "input.ini", "LICENSE", "prepare.py", "prep/prepare.py",
               "prep/link_modules.py", "prep/link_libc.py", "prep/content_profile.py")
    engine.mkdir(parents=True)
    with (engine / "MANIFEST.tsv").open("w", encoding="utf-8", newline="") as stream:
        rows = csv.writer(stream, delimiter="\t", lineterminator="\n")
        rows.writerow(("file", "sha256", "msys2_package", "license"))
        for name in payload:
            data = f"stand-in {name}\n".encode()
            write(engine / name, data)
            rows.writerow((name, digest(data), "", "fixture"))
    for name in ("olserver.py", "roster_decode.py", "card_import.py", "python/python.exe",
                 "tables/ol-messages.csv", "replies/fixture.bin", "manual_mode.py", "LICENSE.txt"):
        write(server / name, f"stand-in {name}\n".encode())
    write(scratch / "tools/engine-source.txt", b"Stand-in engine source notice.\n")
    stage = runpy.run_path(str(packager))["stage_runtime"]
    stage.__globals__["REPO"] = scratch
    bundle = scratch / "bundle"
    stage(bundle, OLD, engine, server)
    executable = b"Stand-in executable; not a game file.\n"
    write(base / "eboot.bin", executable)
    directories = ("PS4", "CROSS", "FLUX", "FRONTEND")
    for name in directories:
        (base / name).mkdir()
    shutil.copytree(bundle / "runtime" / OLD, install / "runtime" / OLD)
    shutil.copytree(bundle / "manifests" / OLD, install / "manifests" / OLD)
    server_version = json.loads((bundle / "manifests" / OLD / "server.json").read_bytes())["version"]
    write(install / "manifests/server-state-version.txt", (server_version + "\n").encode("ascii"))
    write(install / "manifests/runtime.txt", (OLD + "\n").encode("ascii"))
    record = {"schema": 1, "title_id": "CUSA35521", "mode": "in_place",
              "base": {"path": str(base), "version": "1.00",
                       "executable": {"sha256": digest(executable), "size": len(executable)},
                       "directory_bytes": {name: 0 for name in directories}},
              "created_utc": "2026-11-20T12:00:00Z"}
    write(install / "data/games/CUSA35521/game.json",
          (json.dumps(record, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8"))
    write(install / "manifests/game-ready.txt", b"CUSA35521\n")
    write(install / "data/profiles/default/engine/save.dat", b"player save\n")
    shutil.rmtree(scratch)
    return install


class Tree:
    """A portable show23-pc tree as a player has it, with a Show 23 install beside it."""

    def __init__(self, ctx, case, initial, *, old_bootstrap=False):
        self.ctx = ctx
        self.root = ctx.root / case
        self.top = self.root / "Old Launcher"
        self.data = self.top / "show23-pc"
        self.versions = self.data / "versions"
        self.bootstrap = self.top / "show23-pc.exe"
        self.properties = self.data / "user/properties.json"
        self.name = "s6-" + uuid.uuid4().hex[:10]
        self.new_data = self.top / f"show-pc-test-{self.name}"
        self.new_exe = self.top / "show-pc.exe"
        self.install = stand_in_install(self.root / "Show 23 install", ctx.packager_028)
        archive = ctx.old_zip if initial == OLD else ctx.bridge_zip
        slot, outside = gated(archive, initial, ctx.old if initial == OLD else ctx.bridge)
        for name, data in outside.items():
            write(self.top / name, data)
        for name, data in slot.items():
            write(self.versions / initial / name, data)
        shutil.copyfile(ctx.old_bootstrap if old_bootstrap else ctx.bootstrap, self.bootstrap)
        self.settings = {
            "launcher-update-channel": "beta", "launcher-auto-shortcuts": "true",
            "launcher-shortcut-created": "true", "launcher-start-menu-shortcut-created": "true",
            "launcher-language": "en", "launcher-offline-mode": "false",
            "show23-install": str(self.install), "show23-player-name": "Old Player", "show23-resolution": "720p",
            "show23-fullscreen": "false", "show23-cards-offered": "true",
        }
        write(self.properties, json_bytes(self.settings))
        write(self.versions / "channel.txt", b"show23-pc channel 1\nbeta\n")
        write(self.data / "fixture-mode", BRIDGE.encode("ascii"))
        features.stage_bundle(self.data / "fixture-bundle")
        self.engine_log = self.root / "engine.json"
        temp = self.root / "temp"
        temp.mkdir(exist_ok=True)
        ports = fresh_ports(3)
        self.env = {key: value for key, value in os.environ.items() if not key.upper().startswith("SHOW23_FIXTURE_")}
        self.env.update(TEMP=str(temp), TMP=str(temp), SHOW23_FIXTURE_ENGINE_OUTPUT=str(self.engine_log),
                        SHOW23_FIXTURE_SERVER_PORTS=f"{ports[1]},{ports[2]}")

    def flags(self):
        return ["-portable", "-test-instance", self.name, "--update-fixture"]

    def headless(self, port, action, expect_codes=(0,), **extra):
        env = dict(self.env, SHOW23_FIXTURE_PORT=str(port), SHOW23_FIXTURE_ACTION=action, **extra)
        run = subprocess.run([self.bootstrap, *self.flags()], cwd=self.top, env=env, capture_output=True,
                             timeout=300, creationflags=subprocess.CREATE_NO_WINDOW)
        error = self.data / "fixture-error.txt"
        assert run.returncode in expect_codes, (run.returncode, error.read_text() if error.exists() else run.stderr)
        return run.returncode

    @contextlib.contextmanager
    def page(self, port, timeout=40, **extra):
        """The launcher with its page, as a versioned test instance on the loopback feed."""
        debug = fresh_ports(1)[0]
        env = dict(self.env, SHOW23_FIXTURE_PORT=str(port), SHOW23_FIXTURE_ACTION="ui", **extra)
        log = self.root / f"launcher-{uuid.uuid4().hex[:6]}.log"
        with log.open("wb") as stream:
            process = subprocess.Popen([self.bootstrap, *self.flags(), "--remote-debugging-port", str(debug)],
                                       cwd=self.top, env=env, stdin=subprocess.DEVNULL, stdout=stream,
                                       stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        launcher = None
        try:
            launcher = launcher_cdp.attach(self.name, debug, process, timeout=timeout)
            launcher.process = process
            yield launcher
        finally:
            if launcher:
                if process.poll() is None:
                    with contextlib.suppress(OSError, RuntimeError, ConnectionError):
                        launcher.command("close", {"confirmed": True})
                launcher.connection.close()
            try:
                process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            end_processes(self.versions / BRIDGE / SLOT_EXE, self.ctx.root)

    def pointer(self):
        return (self.versions / "pointer.txt").read_text(encoding="ascii")

    def old_tree(self):
        skip = VOLATILE + ("show23-pc/fixture-bundle", "show23-pc/fixture-install", "show23-pc/user/properties.json",
                           "show23-pc/user/verified-show-pc-move.bin",
                           f"show-pc-test-{self.name}", "show-pc.exe", ".show-pc-move")
        return tree_digest(self.top, skip)

    def install_tree(self):
        return tree_digest(self.install, ("manifests/runtime.lock",))

    def saved(self):
        """The old properties without the release lookups that this launcher's own updater keeps."""
        values = json.loads(self.properties.read_bytes())
        assert not any(MOVE_REPO in key for key in values), values
        return {key: value for key, value in values.items() if not key.startswith("release-cache-")}

    def mutexes(self):
        return [name for name in (f"show23-pc-test-{self.name}", f"show23-pc-app-test-{self.name}") if mutex_exists(name)]


def shot(launcher, label):
    if SCREENSHOTS is None:
        return None
    path = SCREENSHOTS / f"stage6-{label}.png"
    launcher.screenshot(path)
    return str(path)


def move_state(launcher, *states, timeout=60):
    return launcher.wait_command("get-move-to-show-pc", lambda status: status["state"] in states, timeout=timeout)


def card_shows(launcher, text):
    return launcher.evaluate(f"!document.getElementById('move-card').hidden && "
                             f"document.getElementById('move-card').textContent.includes({json.dumps(text)})")


def move_button(launcher, name, *, click=False):
    return launcher.evaluate(f"""(() => {{
        const button = document.getElementById({json.dumps(name)});
        if (button.closest('#move-card').hidden || button.hidden || button.disabled) return false;
        {"button.click();" if click else ""}
        return true;
    }})()""")


def click_move(launcher):
    wait_for(lambda: move_button(launcher, "move-start", click=True), 20, "an enabled Move button")


# ---- cases ----

def bridge_package(ctx):
    """B0: the real bridge package has 0.2.8's names, layout and runtime; the receipt admits 0.2.x updaters."""
    def listing(archive, version):
        with ZipFile(archive) as package:
            names = [name.replace(f"-{version}-", "-<v>-").replace(f"versions/{version}/", "versions/<v>/")
                     for name in package.namelist()]
            slot = f"show23-pc-{version}-win64-native-portable/show23-pc/versions/{version}/"
            runtime = {name[len(slot):]: digest(package.read(name)) for name in package.namelist()
                       if name.startswith((slot + "runtime/", slot + "manifests/0.2.8/", slot + "LICENSES/engine/"))
                       or name in (slot + "manifests/runtime.txt", slot + "LICENSES/server.txt")}
            inventory = package.read(slot + "version.txt").decode("ascii")
        return names, runtime, inventory

    old_names, old_runtime, _ = listing(ctx.old_zip, OLD)
    new_names, new_runtime, inventory = listing(ctx.bridge_zip, BRIDGE)
    added = sorted(set(new_names) - set(old_names))
    removed = sorted(set(old_names) - set(new_names))
    ui = "show23-pc-<v>-win64-native-portable/show23-pc/versions/<v>/ui/assets/js/app/move-view.js"
    expect(added, [ui])
    expect(removed, [])
    expect(new_runtime, old_runtime)
    assert len(new_runtime) > 300 and inventory.startswith(f"show23-pc version 1\nversion {BRIDGE}\nchannel {BRIDGE_CHANNEL}\n")
    receipt = json.loads((ctx.bridge_dist / "launcher.json").read_bytes())
    sums = (ctx.bridge_dist / "SHA256SUMS.txt").read_text(encoding="ascii")
    zip_name = f"show23-pc-{BRIDGE}-win64-native-portable.zip"
    expect((receipt["version"], receipt["min_launcher"], receipt["files"][0]["path"]), (BRIDGE, "0.2.0", zip_name))
    expect(receipt["files"][0]["sha256"], file_digest(ctx.bridge_zip))
    expect(sums, f"{receipt['files'][0]['sha256']}  {zip_name}\n")
    exe = ZipFile(ctx.bridge_zip).read(f"show23-pc-{BRIDGE}-win64-native-portable/show23-pc/versions/{BRIDGE}/{SLOT_EXE}")
    assert b"SHOW23_FIXTURE_PORT" not in exe and (BRIDGE + "\0").encode("utf-16-le") in exe
    return {"paths": len(new_names), "added": added, "runtimeFiles": len(new_runtime), "receipt": receipt}


def show_pc_fixture_zip(ctx):
    """The real show-pc package with show-pc.exe replaced by the show-pc fixture launcher, which runs
    unversioned beside it, plus that launcher's browser and page under its data folder."""
    real = ctx.show_pc_zip
    version = ctx.show_pc_version
    stem = f"show-pc-{version}-win64-native-portable/"
    out = ctx.root / "show-pc-fixture" / real.name
    out.parent.mkdir(parents=True, exist_ok=True)
    with ZipFile(real) as source, ZipFile(out, "w", ZIP_STORED) as target:
        for info in source.infolist():
            if info.filename == stem + "show-pc.exe":
                target.writestr(info.filename, ctx.show_pc_exe.read_bytes())
            else:
                target.writestr(info, source.read(info))
        for folder, prefix in ((ctx.show_pc_cef, "show-pc/data/cef/release/"), (ctx.show_pc_ui, "show-pc/data/launcher-ui/")):
            for path in sorted(folder.rglob("*")):
                if path.is_file():
                    target.write(path, stem + prefix + path.relative_to(folder).as_posix())
    return out


def move_and_back(ctx):
    """B1: 0.2.8 updates to the bridge through its own updater; the bridge's trial opens its page; Home
    offers the move; Play refuses it; one click places the show-pc launcher beside, writes migrate-from.txt,
    starts show-pc.exe and closes; both mutexes go well inside the 60 s the import waits; show-pc imports
    (migrated.txt); the old tree and the install are unchanged; going back: show23-pc.exe starts, turns
    its shortcuts off, shows the move as done and plays the fixture."""
    tree = Tree(ctx, "B1", OLD)
    feed = Feed()
    evidence = {"instance": tree.name}
    try:
        feed.publish(REPO, BRIDGE, release_assets(BRIDGE, "show23-pc", gated_zip(ctx.bridge_zip, BRIDGE, ctx.bridge)))
        fixture_zip = show_pc_fixture_zip(ctx)
        feed.publish(MOVE_REPO, ctx.show_pc_version, release_assets(ctx.show_pc_version, "show-pc", fixture_zip.read_bytes()))
        install_before = tree.install_tree()
        wait_real_launcher_closed()
        (tree.data / "fixture-mode").write_text(OLD, encoding="ascii")
        tree.headless(feed.port, "confirm")
        assert f"current {OLD}\n" in tree.pointer()
        (tree.data / "fixture-mode").write_text(BRIDGE, encoding="ascii")
        wait_real_launcher_closed()
        # 0.2.8 (it knows no "ui" action) updates, restarts, and the bridge's trial opens its page.
        show_pc_port = fresh_ports(1)[0]
        with tree.page(feed.port, timeout=240, SHOW23_FIXTURE_MOVE_DEBUG_PORT=str(show_pc_port)) as launcher:
            pointer = wait_for(lambda: f"current {BRIDGE}\nprevious {OLD}\n" in tree.pointer() and tree.pointer(), 30,
                               "the bridge's trial confirmed")
            evidence["pointer"] = pointer
            assert "trial -\nstarts 0\n" in pointer, pointer
            assert launcher.command("get-launcher-update")["current"] == BRIDGE
            status = move_state(launcher, "available")
            expect((status["version"], Path(status["folder"]), Path(status["source"])),
                   (ctx.show_pc_version, tree.new_data, tree.data))
            wait_for(lambda: card_shows(launcher, "Move to show-pc launcher"), 20, "the Home card")
            wait_for(lambda: move_button(launcher, "move-start"), 20, "an enabled Move button")
            assert not feed.downloads(MOVE_REPO), feed.requests
            evidence["card"] = shot(launcher, "home-card")

            # Busy: the fixture tile plays; the move is refused and nothing is downloaded.
            expect(launcher.command("setup-fixture", {"kind": "folder"}), {"busy": True})
            launcher.wait_command("get-fixture-setup", lambda state: not state["busy"])
            expect(launcher.command("play-fixture", {"playerName": "Old Player"}), True)
            launcher.wait_command("get-fixture-play", lambda state: state["phase"] == "playing", timeout=30)
            expect(launcher.command("start-move-to-show-pc"), {"started": False, "blocked": "playing"})
            busy = move_state(launcher, "available")
            expect(busy["busy"], "playing")
            wait_for(lambda: card_shows(launcher, "Stop Play before moving.") and
                     not move_button(launcher, "move-start"), 10, "a disabled button with the Play refusal")
            evidence["refusedWhilePlaying"] = shot(launcher, "home-card-playing")
            expect(launcher.command("stop-fixture-play"), True)
            launcher.wait_command("get-fixture-play", lambda state: state["phase"] == "idle", timeout=30)
            assert not feed.downloads(MOVE_REPO), feed.requests
            launcher.wait_command("get-move-to-show-pc", lambda status: status["busy"] == "", timeout=30)

            old_before, properties_before = tree.old_tree(), tree.saved()
            held = tree.mutexes()
            expect(len(held), 2)
            evidence["mutexesHeldBeforeClick"] = held
            click_move(launcher)
            # The page goes away with the launcher: watch show-pc.exe start and the two names go.
            started_at = released_at = None
            states = []
            deadline = time.monotonic() + 300
            while released_at is None:
                now = time.monotonic()
                if started_at is None and processes_of(tree.new_exe):
                    started_at = now
                if started_at is not None and not tree.mutexes():
                    released_at = now
                    break
                try:
                    state = launcher.command("get-move-to-show-pc")["state"]
                    if not states or states[-1] != state:
                        states.append(state)
                    assert state != "failed", launcher.command("get-move-to-show-pc")
                except (ConnectionError, OSError, RuntimeError, json.JSONDecodeError):
                    pass
                assert now < deadline, (states, started_at, tree.mutexes())
                time.sleep(0.1)
            launcher.process.wait(timeout=30)
            # A closed test instance (windowless page) ends with 0x80000003 since the test-instance
            # change, whatever closes it; the code is recorded, the release of both names is the check.
            evidence["bridgeExit"] = hex(launcher.process.returncode & 0xFFFFFFFF)
            assert launcher.process.returncode in (0, 0x80000003), evidence
        evidence["states"] = states
        evidence["mutexesReleasedAfterStart"] = round(released_at - started_at, 2)
        assert released_at - started_at < 60, evidence
        expect(feed.downloads(MOVE_REPO), [f"/{MOVE_REPO}/releases/download/v{ctx.show_pc_version}/{name}"
                                           for name in ("launcher.json", "SHA256SUMS.txt", fixture_zip.name)])

        # Beside: exactly show-pc.exe and the data folder (named for this test instance).
        with ZipFile(fixture_zip) as package:
            stem = f"show-pc-{ctx.show_pc_version}-win64-native-portable/"
            wanted = {name[len(stem):]: digest(package.read(info)) for info in package.infolist()
                      for name in [info.filename] if not name.endswith("/") and
                      (name == stem + "show-pc.exe" or name.startswith(stem + "show-pc/"))}
        request = (tree.new_data / "user/migrate-from.txt").read_bytes()
        expect(request, (str(tree.data) + "\r\n").encode("utf-8"))
        assert (tree.data / "user/verified-show-pc-move.bin").is_file()
        evidence["verifiedReceipt"] = True
        assert not (tree.top / ".show-pc-move").exists()
        expect(sorted(path.name for path in tree.top.iterdir()),
               sorted(["README.txt", "SHA256SUMS.txt", "manual", "show-pc.exe", "show23-pc", "show23-pc.exe",
                       tree.new_data.name]))
        for name, sha256 in wanted.items():
            target = tree.new_exe if name == "show-pc.exe" else tree.new_data / name[len("show-pc/"):]
            assert target.is_file() and file_digest(target) == sha256, name

        # show-pc imports once the old launcher is gone.
        done_file = tree.new_data / "user/migrated.txt"
        wait_for(done_file.is_file, 120, "show-pc's migrated.txt")
        done = done_file.read_text(encoding="utf-8")
        assert done.startswith("show-pc migrated 1\n") and f"\nsource {tree.data}\n" in done, done
        assert f"\ninstall {tree.install}\n" in done, done
        evidence["migrated"] = done
        imported = json.loads((tree.new_data / "user/properties.json").read_bytes())
        copied = {key: value for key, value in properties_before.items()
                  if key.startswith("show23-") or key in ("launcher-language", "launcher-offline-mode")}
        # The show-pc launcher (1.0.0 on) repairs a saved player name with spaces once it reads its settings:
        # each space becomes '_' (the game cannot show a space). The old launcher keeps its own spelling.
        repaired = dict(copied, **{"show23-player-name": copied["show23-player-name"].replace(" ", "_")})
        expect({key: imported.get(key) for key in copied}, repaired)
        evidence["repairedPlayerName"] = repaired["show23-player-name"]
        expect(imported.get("launcher-update-channel"), "beta")
        assert "\nchannel beta\n" in done, done
        expect(tree.old_tree(), old_before)
        expect(tree.saved(), properties_before)
        expect(tree.install_tree(), install_before)

        # The result in show-pc, on the page of the very start the bridge made; then show-pc closes. A show-pc
        # test instance that is gone by then (its own page can end it) is opened again for the picture.
        process = None
        try:
            show_pc = ctx.show_pc_cdp.attach(tree.name, show_pc_port, None, timeout=60)
        except TimeoutError:
            evidence["showPcFirstStart"] = {"pageReachable": False, "running": bool(processes_of(tree.new_exe))}
            end_processes(tree.new_exe, ctx.root)
            debug = fresh_ports(1)[0]
            process = subprocess.Popen([tree.new_exe, "-portable", "-test-instance", tree.name,
                                        "--remote-debugging-port", str(debug)], cwd=tree.top, env=tree.env,
                                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                       creationflags=subprocess.CREATE_NO_WINDOW)
            show_pc = ctx.show_pc_cdp.attach(tree.name, debug, process, timeout=60)
        try:
            state = show_pc.wait_command("get-import-show23-pc", lambda value: value["imported"], timeout=30)
            assert not state["oldLauncher"] and state["origin"] == "request", state
            show_pc.wait_command("get-show23", lambda value: value.get("ready") and not value.get("checkingRuntime"),
                                 timeout=60)
            if process is None:
                evidence["showPcCard"] = wait_for(lambda: show_pc.evaluate(
                    "document.getElementById('migration-card').hidden ? '' : "
                    "document.getElementById('migration-card-text').textContent"), 20, "show-pc's import card")
            else:
                evidence["showPcCard"] = show_pc.evaluate("document.getElementById('migration-card').textContent")
            evidence["showPc"] = shot(show_pc, "show-pc-imported")
            for pid in processes_of(tree.new_exe):
                windows = features.visible_windows(pid)
                assert not windows, windows
            with contextlib.suppress(OSError, RuntimeError, ConnectionError):
                show_pc.command("close", {"confirmed": True})
        finally:
            show_pc.connection.close()
        if process is not None:
            with contextlib.suppress(subprocess.TimeoutExpired):
                process.wait(timeout=20)
        wait_for(lambda: not processes_of(tree.new_exe), 30, "show-pc closed")
        expect(tree.install_tree(), install_before)

        # Going back.
        with tree.page(feed.port) as launcher:
            moved = move_state(launcher, "moved")
            expect(Path(moved["exe"]), tree.new_exe)
            launcher.wait_command("get-show23", lambda value: value.get("ready") and not value.get("checkingRuntime"),
                                  timeout=60)
            expect(launcher.command("setup-fixture", {"kind": "folder"}), {"busy": True})
            launcher.wait_command("get-fixture-setup", lambda state: not state["busy"])
            tree.engine_log.unlink(missing_ok=True)
            expect(launcher.command("play-fixture", {"playerName": "Old Player"}), True)
            seen = []
            try:
                launcher.wait_command("get-fixture-play", lambda state: seen.append(state["phase"]) or
                                      state["phase"] == "playing", timeout=30)
                wait_for(tree.engine_log.is_file, 20, "the dummy engine's trace")
                trace = json.loads(tree.engine_log.read_bytes())
                assert Path(trace["argv"][0]).name == "bb-probe.exe" and trace["environment"]["BB_USER_NAME"] == "Old Player"
                expect(launcher.command("stop-fixture-play"), True)
                evidence["playBack"] = launcher.wait_command("get-fixture-play", lambda state: seen.append(state["phase"])
                                                             or state["phase"] == "idle", timeout=30)
            except (ConnectionError, OSError) as error:
                time.sleep(2)
                raise AssertionError(f"{error}; phases {seen}; launcher exit {launcher.process.poll()}, "
                                     f"log {(tree.versions / 'bootstrap.log').read_text(errors='replace')[-200:]!r}")
            # The picture after Play: a page redraw while Play starts can end a test instance.
            wait_for(lambda: card_shows(launcher, "Moved to the show-pc launcher"), 20, "the moved card")
            wait_for(lambda: launcher.evaluate("document.getElementById('game-state').textContent === 'Ready' && "
                                               "!document.getElementById('play').disabled"), 60, "a settled Home")
            evidence["moved"] = shot(launcher, "home-moved")
            windows = features.visible_windows(launcher.process.pid)
            assert not windows, windows
        after = tree.saved()
        expect(after, dict(properties_before, **{"launcher-auto-shortcuts": "false"}))
        expect(tree.old_tree(), old_before)
        expect(tree.install_tree(), install_before)
        assert f"current {BRIDGE}\nprevious {OLD}\n" in tree.pointer()
        assert not list(tree.root.rglob("*.lnk"))
        evidence["importedSettings"] = sorted(copied)
        evidence["oldPropertyChanges"] = {"launcher-auto-shortcuts": "false"}
        evidence["installTreeSha256"] = digest(json_bytes(install_before))
        evidence["feedRequests"] = feed.requests
        return evidence
    finally:
        feed.close()
        for exe in (tree.new_exe, tree.versions / BRIDGE / SLOT_EXE):
            end_processes(exe, ctx.root)


def crash_before_confirm(ctx):
    """B2: a bridge that crashes before confirming its start: the 0.2.8 bootstrap logic gives it its two
    trial starts and goes back to 0.2.8 on its own; nothing beside the tree is created."""
    tree = Tree(ctx, "B2", OLD, old_bootstrap=True)
    feed = Feed()
    try:
        feed.publish(REPO, BRIDGE, release_assets(BRIDGE, "show23-pc", gated_zip(ctx.bridge_zip, BRIDGE, ctx.bridge)))
        wait_real_launcher_closed()
        (tree.data / "fixture-mode").write_text(OLD, encoding="ascii")
        tree.headless(feed.port, "confirm")
        (tree.data / "fixture-mode").write_text(BRIDGE, encoding="ascii")
        wait_real_launcher_closed()
        code = tree.headless(feed.port, "update", expect_codes=(0, 4), SHOW23_FIXTURE_BAD_VERSION=BRIDGE,
                             SHOW23_FIXTURE_BAD_MODE="crash")
        pointer = tree.pointer()
        assert f"current {OLD}\n" in pointer and "trial -\nstarts 0\n" in pointer, pointer
        assert f"failed {BRIDGE} " in pointer and " exit:112\n" in pointer, pointer
        log = (tree.versions / "bootstrap.log").read_text(encoding="utf-8", errors="replace")
        assert log.count(f"launch {BRIDGE} (trial)") == 2, log
        wait_real_launcher_closed()
        (tree.data / "fixture-mode").write_text(OLD, encoding="ascii")
        tree.headless(feed.port, "confirm")
        assert f"current {OLD}\n" in tree.pointer()
        assert (tree.data / f"fixture-confirmed-{OLD}.txt").is_file()
        assert not tree.new_exe.exists() and not tree.new_data.exists()
        expect(tree.saved(), tree.settings)
        return {"exitCode": code, "pointer": pointer}
    finally:
        feed.close()


def refusals(ctx):
    """B3: refusals on a bridge tree: a download prefix that is not show-pc's (never asked for), a wrong
    SHA256SUMS.txt, a ZIP whose bytes do not match, an interrupted move (cleaned up, or finished from its
    placed folder), a partial and an existing show-pc beside (never overwritten)."""
    tree = Tree(ctx, "B3", BRIDGE)
    feed = Feed()
    evidence = {}
    real = ctx.show_pc_zip.read_bytes()
    version = ctx.show_pc_version
    good = release_assets(version, "show-pc", real)
    nothing_beside = lambda: not tree.new_exe.exists() and not tree.new_data.exists() and \
        not (tree.top / ".show-pc-move").exists()
    try:
        feed.publish(REPO, BRIDGE, release_assets(BRIDGE, "show23-pc", b"not used"))
        old_before = None

        feed.publish(MOVE_REPO, version, good, url_repo="ChronoRixun/show-pc-launcher-mirror")
        with tree.page(feed.port) as launcher:
            status = move_state(launcher, "check-failed")
            old_before = tree.old_tree()
            properties_before = tree.saved()
            assert "missing its ZIP" in status["error"], status
            assert launcher.evaluate("document.getElementById('move-card').hidden") is True
            expect(launcher.command("start-move-to-show-pc"), {"started": False, "blocked": "unavailable"})
        assert not feed.downloads(MOVE_REPO) and not feed.downloads("ChronoRixun/show-pc-launcher-mirror"), feed.requests
        assert nothing_beside()
        evidence["prefix"] = status

        # A sibling folder that this launcher did not create must survive both startup and a move.
        feed.publish(MOVE_REPO, version, good)
        work = tree.top / ".show-pc-move"
        sentinel = work / "keep.txt"
        write(sentinel, b"Keep this unrelated file.\n")
        work_before = tree_digest(work)
        with tree.page(feed.port) as launcher:
            move_state(launcher, "available")
            assert sentinel.is_file(), "Startup removed an unrelated .show-pc-move folder"
            click_move(launcher)
            failed = move_state(launcher, "failed")
            assert ".show-pc-move already exists" in failed["error"], failed
            assert not feed.downloads(MOVE_REPO), feed.requests
        expect(tree_digest(work), work_before)
        assert not tree.new_exe.exists() and not tree.new_data.exists()
        evidence["unownedWorkFolder"] = failed["error"]
        sentinel.unlink()
        work.rmdir()

        bad_sums = dict(good, **{"SHA256SUMS.txt": f"{'0' * 64}  {ctx.show_pc_zip.name}\n".encode()})
        feed.publish(MOVE_REPO, version, bad_sums)
        damaged = bytearray(real)
        damaged[len(damaged) // 2] ^= 0xFF
        bad_zip = dict(good, **{ctx.show_pc_zip.name: bytes(damaged)})
        for label, assets, text in (("sums", bad_sums, "SHA256SUMS.txt does not match"),
                                    ("zip", bad_zip, "does not match its SHA-256")):
            feed.publish(MOVE_REPO, version, assets)
            with tree.page(feed.port) as launcher:
                move_state(launcher, "available")
                click_move(launcher)
                failed = move_state(launcher, "failed", timeout=180)
                assert text in failed["error"], failed
                wait_for(lambda: card_shows(launcher, "Nothing beside this launcher was changed"), 20, "the failure")
                if label == "zip":
                    evidence["failedShot"] = shot(launcher, "home-card-failed")
            assert nothing_beside(), label
            evidence[label] = failed["error"]

        feed.publish(MOVE_REPO, version, good)
        # A complete-looking sibling with no receipt is refused before any launch or migration write.
        write(tree.new_exe, b"Stand-in for an unknown executable")
        tree.new_data.mkdir()
        with tree.page(feed.port) as launcher:
            move_state(launcher, "present")
            expect(launcher.command("finish-move-to-show-pc"), {"started": False, "blocked": "unverified"})
            expect(move_state(launcher, "unverified")["pid"], 0)
            wait_for(lambda: card_shows(launcher, "download a fresh copy"), 20, "the unverified copy message")
            assert not (tree.new_data / "user/migrate-from.txt").exists()
            tree.new_exe.rename(tree.root / "unverified.exe.aside")
            tree.new_data.rename(tree.root / "unverified-data-aside")
            move_state(launcher, "available")
        evidence["missingReceipt"] = "unverified"
        for cut, placed, changed in (("M1-downloaded", False, False), ("M2-extracted", False, False),
                                     ("M3-folder-placed", True, True), ("M3-folder-placed", True, False)):
            with tree.page(feed.port, SHOW23_FIXTURE_KILL_AT=cut) as launcher:
                move_state(launcher, "available")
                expect(launcher.command("start-move-to-show-pc"), {"started": True, "blocked": ""})
                launcher.process.wait(timeout=180)
                expect(launcher.process.returncode, 111)
            assert (tree.top / ".show-pc-move").is_dir(), cut
            expect(tree.new_data.is_dir(), placed)
            assert not tree.new_exe.exists(), cut
            if changed:
                write(tree.new_data / "versions" / version / "show-pc-launcher.exe", b"Changed slot stand-in")
            with tree.page(feed.port) as launcher:
                status = move_state(launcher, "unverified" if changed else "present" if placed else "available")
                if changed:
                    expect(launcher.command("finish-move-to-show-pc"), {"started": False, "blocked": "unverified"})
                    expect(status["pid"], 0)
                    wait_for(lambda: card_shows(launcher, "download a fresh copy"), 20, "the recovery refusal")
                elif placed:
                    wait_for(lambda: card_shows(launcher, "already beside this one"), 20, "the present card")
                    evidence["presentShot"] = shot(launcher, "home-card-present")
            assert not (tree.top / ".show-pc-move").exists(), cut
            expect(tree.new_exe.is_file(), placed and not changed)
            evidence[cut + ("-changed" if changed else "")] = status["state"]
            if changed:
                tree.new_data.rename(tree.root / "changed-data-aside")
        expect((tree.new_data / "user/migrate-from.txt").read_bytes(), (str(tree.data) + "\r\n").encode("utf-8"))
        assert not (tree.new_data / "user/migrated.txt").exists()

        # An existing show-pc beside is never replaced; one half of it is only explained.
        downloads = len(feed.downloads(MOVE_REPO))
        exe = tree.new_exe.read_bytes()
        data_before = tree_digest(tree.new_data)
        tree.new_exe.rename(tree.root / "show-pc.exe.aside")
        with tree.page(feed.port) as launcher:
            partial = move_state(launcher, "partial")
            expect(launcher.command("start-move-to-show-pc"), {"started": False, "blocked": "exists"})
            expect(launcher.command("finish-move-to-show-pc"), {"started": False, "blocked": "missing"})
            wait_for(lambda: card_shows(launcher, "but not both"), 20, "the partial card")
        (tree.root / "show-pc.exe.aside").rename(tree.new_exe)
        with tree.page(feed.port) as launcher:
            present = move_state(launcher, "present")
            expect(launcher.command("check-move-to-show-pc")["state"], "present")
            expect(launcher.command("start-move-to-show-pc"), {"started": False, "blocked": "exists"})
            wait_for(lambda: move_button(launcher, "move-open"), 20, "an enabled Open button")
        expect(len(feed.downloads(MOVE_REPO)), downloads)
        expect(tree.new_exe.read_bytes(), exe)
        expect(tree_digest(tree.new_data), data_before)
        expect(tree.old_tree(), old_before)
        expect(tree.saved(), properties_before)
        tree.new_exe.write_bytes(b"Changed entry stand-in")
        with tree.page(feed.port) as launcher:
            move_state(launcher, "present")
            expect(launcher.command("finish-move-to-show-pc"), {"started": False, "blocked": "unverified"})
            expect(move_state(launcher, "unverified")["pid"], 0)
        evidence["changedEntry"] = "unverified"
        evidence.update(partial=partial["state"], present=present["state"], feedRequests=feed.requests)
        return evidence
    finally:
        feed.close()
        end_processes(tree.versions / BRIDGE / SLOT_EXE, ctx.root)


class Matrix:
    def __init__(self, args):
        self.__dict__.update(vars(args))
        self.root = self.work.resolve()
        scope = (SOURCE / "build/update-e2e").resolve()
        if scope not in self.root.parents:
            raise ValueError("Choose a new disposable folder under build/update-e2e.")
        self.root.mkdir(parents=True)
        self.results = []
        self.bridge_zip = self.bridge_dist / f"show23-pc-{BRIDGE}-win64-native-portable.zip"
        self.show_pc_zip = next(self.show_pc_dist.glob("show-pc-*-win64-native-portable.zip"))
        self.show_pc_version = re.fullmatch(r"show-pc-(.+)-win64-native-portable\.zip", self.show_pc_zip.name)[1]
        # The show-pc launcher's files, copied so the run does not depend on that tree meanwhile.
        inputs = self.root / "inputs"
        shutil.copytree(self.show_pc_source / "build/runtime/x64/Release/cef", inputs / "cef")
        shutil.copytree(self.show_pc_source / "src/launcher-ui", inputs / "launcher-ui")
        shutil.copyfile(self.show_pc_exe, inputs / "show-pc.exe")
        self.show_pc_cef, self.show_pc_ui, self.show_pc_exe = inputs / "cef", inputs / "launcher-ui", inputs / "show-pc.exe"
        sys.path.insert(0, str(self.show_pc_source / "tools"))
        spec = importlib.util.spec_from_file_location("show_pc_cdp", self.show_pc_source / "tools/dev/launcher_cdp.py")
        self.show_pc_cdp = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.show_pc_cdp)

    def record(self, case, expected, callback):
        if self.cases and case not in self.cases.split(","):
            return
        row = {"id": case, "expected": expected}
        started = time.monotonic()
        try:
            row["actual"] = callback()
            row["result"] = "pass"
        except Exception as error:
            row["result"] = "fail"
            row["actual"] = {"error": str(error), "traceback": traceback.format_exc(limit=8)}
        row["seconds"] = round(time.monotonic() - started, 1)
        self.results.append(row)
        (self.root / "results.json").write_bytes(json_bytes(self.results))
        print(f"{row['result'].upper():4} {case} ({row['seconds']} s): {expected}", flush=True)
        if row["result"] == "fail":
            print("     " + str(row["actual"]["error"])[:900], flush=True)


def main():
    global SCREENSHOTS
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    path = lambda value: Path(value).resolve()
    for name in ("work", "bootstrap", "bridge", "old", "old-bootstrap", "old-zip", "bridge-dist", "show-pc-dist", "show-pc-exe",
                 "show-pc-source", "packager-028"):
        parser.add_argument("--" + name, type=path, required=True)
    parser.add_argument("--screenshots", type=path)
    parser.add_argument("--cases")
    args = parser.parse_args()
    SCREENSHOTS = args.screenshots
    if SCREENSHOTS:
        SCREENSHOTS.mkdir(parents=True, exist_ok=True)
    ctx = Matrix(args)
    ctx.record("B0", "The bridge package keeps 0.2.8's names, layout and runtime.", lambda: bridge_package(ctx))
    ctx.record("B1", "0.2.8 -> bridge, move to show-pc, import, and back to show23-pc.exe.", lambda: move_and_back(ctx))
    ctx.record("B2", "A bridge crash before confirming goes back to 0.2.8.", lambda: crash_before_confirm(ctx))
    ctx.record("B3", "Refusals: release validation, staging ownership, missing receipt, and changed recovery or entry files.",
               lambda: refusals(ctx))
    failures = sum(row["result"] != "pass" for row in ctx.results)
    print(f"{len(ctx.results)} cases, {failures} failed")
    return 1 if failures or not ctx.results else 0


if __name__ == "__main__":
    sys.exit(main())
