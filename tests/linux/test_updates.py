from contextlib import ExitStack
import hashlib
from http.client import HTTPMessage
import io
import json
import os
from pathlib import Path
from string import Formatter
import sys
import subprocess
import tarfile
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import HTTPError, URLError
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/desktop"))
import language
from model import Library, PORTABLE_DATA_NAME, PORTABLE_MARKER_NAME, atomic_json
import updates


LINUX = "linux-x86_64"
WINDOWS = "windows-x86_64"


def release(version, system, *, appimage=False, **flags):
    suffix = "AppImage" if appimage else "zip" if system == WINDOWS else "tar.gz"
    name = f"{updates.NAME}-{version}-{system}.{suffix}"
    tag = f"v{version}"
    url = f"https://github.com/{updates.REPOSITORY}/releases/download/{tag}/{name}"
    return {"tag_name": tag, "assets": [{"name": name, "state": "uploaded",
            "browser_download_url": url, "size": 1200, "digest": "sha256:" + "a" * 64}], **flags}


class MetadataResponse(io.BytesIO):
    def __init__(self, data, url="https://release-assets.githubusercontent.com/manifest"):
        super().__init__(json.dumps(data).encode())
        self.url = url

    def geturl(self):
        return self.url


class DownloadResponse(io.BytesIO):
    def __init__(self, data, *, status=200, headers=None, error=None):
        super().__init__(data)
        self.status = status
        self.headers = headers or {}
        self.error = error

    def geturl(self):
        return "https://release-assets.githubusercontent.com/package"

    def read1(self, size):
        block = super().read1(size)
        if not block and self.error:
            raise self.error
        return block


def http_error(url, code, headers=None, content=b""):
    message = HTTPMessage()
    for name, value in (headers or {}).items():
        message[name] = value
    return HTTPError(url, code, "test response", message, io.BytesIO(content))


class DownloadTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        folder = stack.enter_context(tempfile.TemporaryDirectory())
        self.archive = Path(folder) / "asset.tar.gz"
        self.payload = b"abcdef123456"
        self.update = updates.Update("1.0.1", LINUX, self.archive.name, "https://github.com/fixture",
                                     len(self.payload), hashlib.sha256(self.payload).hexdigest())
        self.progress = []
        self.open_url = stack.enter_context(patch("updates.urlopen"))
        self.sleep = stack.enter_context(patch("updates.time.sleep"))

    def download(self, *responses):
        self.open_url.side_effect = responses
        updates.download(self.update, self.archive, self.progress.append)

    def stage(self, *responses):
        root = self.archive.parent
        program, data = root / "installed", root / "player"
        program.mkdir()
        data.mkdir()
        (program / "release.json").write_text(json.dumps({"version": "1.0.0", "platform": LINUX}))
        (program / updates.launcher_filename(LINUX)).write_bytes(b"installed")
        self.open_url.side_effect = responses
        return updates.stage_update(program, data, "1.0.0", self.update, self.progress.append)

    def assert_install_unchanged(self):
        root = self.archive.parent
        executable = root / "installed" / updates.launcher_filename(LINUX)
        self.assertEqual(executable.read_bytes(), b"installed")
        self.assertEqual(list(root.glob(".sotc-update-*")), [])

    def ranges(self):
        requests = [call.args[0] for call in self.open_url.call_args_list]
        for request in requests:
            self.assertEqual(request.full_url, self.update.url)
            self.assertEqual(request.get_header("Accept-encoding"), "identity")
        return [request.get_header("Range") for request in requests]

    def test_resumes_after_midstream_timeout(self):
        self.download(DownloadResponse(self.payload[:4], error=TimeoutError("read timed out")),
                      DownloadResponse(self.payload[4:], status=206, headers={"Content-Range": "bytes 4-11/12"}))
        self.assertEqual(self.ranges(), [None, "bytes=4-"])
        self.assertEqual(self.archive.read_bytes(), self.payload)
        self.assertEqual(self.progress, [4 / 12, 1])
        self.sleep.assert_called_once_with(1)

    def test_restarts_when_server_returns_full_response(self):
        self.download(DownloadResponse(b"old!", error=ConnectionResetError()),
                      DownloadResponse(self.payload))
        self.assertEqual(self.ranges(), [None, "bytes=4-"])
        self.assertEqual(self.archive.read_bytes(), self.payload)
        self.assertEqual(self.progress, [4 / 12, 0, 1])

    def test_restarts_when_server_returns_an_incompatible_range(self):
        for rejected in (DownloadResponse(b"incorrect", status=206, headers={"Content-Range": "bytes 3-11/12"}),
                         http_error(self.update.url, 416)):
            with self.subTest(rejected=rejected):
                self.open_url.reset_mock()
                self.progress.clear()
                self.download(DownloadResponse(self.payload[:4]),
                              rejected, DownloadResponse(self.payload))
                self.assertEqual(self.ranges(), [None, "bytes=4-", None])
                self.assertEqual(self.archive.read_bytes(), self.payload)
                self.archive.unlink()

    def test_retries_transient_http_status_and_connection_timeout(self):
        self.download(http_error(self.update.url, 503), URLError(TimeoutError("connect timed out")),
                      DownloadResponse(self.payload))
        self.assertEqual(self.ranges(), [None, None, None])
        self.assertEqual(self.archive.read_bytes(), self.payload)
        self.assertEqual([call.args for call in self.sleep.call_args_list], [(1,), (2,)])

    def test_rejects_corrupt_resumed_download_before_unpacking(self):
        with (patch("updates.unpack") as unpack, self.assertRaisesRegex(ValueError, "SHA-256")):
            self.stage(DownloadResponse(b"old!", error=TimeoutError("read timed out")),
                       DownloadResponse(self.payload[4:], status=206, headers={"Content-Range": "bytes 4-11/12"}))
        unpack.assert_not_called()
        self.assertEqual(self.ranges(), [None, "bytes=4-"])
        self.assert_install_unchanged()

    def test_refuses_permanent_http_errors(self):
        with self.assertRaises(HTTPError):
            self.download(http_error(self.update.url, 404))
        self.assertEqual(self.ranges(), [None])
        self.sleep.assert_not_called()

    def test_stage_cleans_partial_after_retry_limit(self):
        with self.assertRaisesRegex(TimeoutError, "connect timed out"):
            self.stage(DownloadResponse(self.payload[:4], error=TimeoutError("read timed out")),
                       TimeoutError("connect timed out"), TimeoutError("connect timed out"))
        self.assertEqual(self.ranges(), [None, "bytes=4-", "bytes=4-"])
        self.assert_install_unchanged()


class UpdateTests(unittest.TestCase):
    def test_release_notes_use_the_selected_stable_platform_tag(self):
        current = release("1.0.3", LINUX, draft=False, prerelease=False, body="## Changes\n- Fixed an issue.")
        current["tag_name"] = "linux-v1.0.3"
        current["assets"][0]["browser_download_url"] = current["assets"][0]["browser_download_url"].replace(
            "/v1.0.3/", "/linux-v1.0.3/")
        selected = updates.select_update([current], "1.0.2", LINUX)
        with patch("updates.github_metadata", return_value=current) as metadata:
            self.assertEqual(updates.fetch_release_notes(selected), current["body"])
        self.assertEqual(metadata.call_args.args[0], updates.RELEASE_BY_TAG + "linux-v1.0.3")
        self.assertTrue(selected.release_url.endswith("/releases/tag/linux-v1.0.3"))
        for invalid in (dict(current, tag_name="v1.0.4"), dict(current, draft=True),
                        dict(current, prerelease=True)):
            with (patch("updates.github_metadata", return_value=invalid),
                  self.assertRaises(ValueError)):
                updates.fetch_release_notes(selected)

    def test_appimage_check_selects_its_own_asset(self):
        tarball = release("1.0.2", LINUX, draft=False, prerelease=False)
        image = release("1.0.2", LINUX, appimage=True)
        bundle = dict(tarball, assets=tarball["assets"] + image["assets"])
        with (patch("updates.platform_id", return_value=LINUX),
              patch("updates.https_context"),
              patch("updates.github_metadata", return_value=bundle)):
            self.assertTrue(updates.check_for_update("1.0.1", appimage=True).name.endswith(".AppImage"))
            self.assertTrue(updates.check_for_update("1.0.1").name.endswith(".tar.gz"))
        self.assertIsNone(updates.select_update([tarball], "1.0.1", LINUX, appimage=True))

    def test_linux_context_uses_system_bundle_and_respects_explicit_trust(self):
        with tempfile.TemporaryDirectory() as directory:
            bundle = Path(directory) / "ca-bundle.pem"
            bundle.touch()
            with (patch("updates.sys.platform", "linux"),
                  patch("updates.LINUX_CA_BUNDLES", (bundle.with_name("missing.pem"), bundle)),
                  patch("updates.ssl.create_default_context") as create,
                  patch.dict(os.environ, {}, clear=True)):
                self.assertIs(updates.https_context(), create.return_value)
                create.return_value.load_verify_locations.assert_called_once_with(cafile=str(bundle))
                for override in ("SSL_CERT_FILE", "SSL_CERT_DIR"):
                    create.return_value.reset_mock()
                    with patch.dict(os.environ, {override: str(bundle)}):
                        updates.https_context()
                    create.return_value.load_verify_locations.assert_not_called()

    def test_version_platform_origin_and_digest(self):
        candidates = [release("1.0.2", WINDOWS), release("1.0.9", LINUX),
                      release("1.0.10", LINUX), release("1.1.0", LINUX, prerelease=True),
                      release("1.2.0", LINUX, draft=True)]
        external = release("2.0.0", LINUX)
        external["assets"][0]["browser_download_url"] = "https://example.invalid/archive"
        missing_digest = release("2.1.0", LINUX)
        missing_digest["assets"][0]["digest"] = None
        candidates.extend((external, missing_digest))
        self.assertEqual(updates.select_update(candidates, "1.0.8", LINUX).version, "1.0.10")
        self.assertEqual(updates.select_update(candidates, "1.0.1", WINDOWS).version, "1.0.2")
        self.assertIsNone(updates.select_update(candidates, "1.0.10", LINUX))

    @patch("updates.platform_id", return_value=LINUX)
    @patch("updates.https_context")
    def test_manifest_is_sufficient_for_update_and_current_version(self, context, _platform):
        latest = release("1.0.3", LINUX, draft=False, prerelease=False)
        for current, expected in (("1.0.2", "1.0.3"), ("1.0.3", None), ("1.0.4", None)):
            with (self.subTest(current=current),
                  patch("updates.urlopen", return_value=MetadataResponse(latest)) as open_url):
                result = updates.check_for_update(current)
                self.assertEqual(result.version if result else None, expected)
                if result:
                    self.assertEqual((result.system, result.size, result.sha256), (LINUX, 1200, "a" * 64))
                open_url.assert_called_once()
                self.assertEqual(open_url.call_args.args[0].full_url, updates.MANIFEST)
                self.assertIs(open_url.call_args.kwargs["context"], context.return_value)

    @patch("updates.platform_id", return_value=LINUX)
    @patch("updates.https_context")
    def test_api_fallback_for_missing_manifest_or_platform(self, _context, _platform):
        latest = release("1.0.4", WINDOWS, draft=False, prerelease=False)
        for primary in (http_error(updates.MANIFEST, 404), MetadataResponse(latest)):
            with patch("updates.urlopen", side_effect=[primary, MetadataResponse(
                    [release("1.0.3", LINUX)], updates.RELEASES)]) as open_url:
                self.assertEqual(updates.check_for_update("1.0.2").version, "1.0.3")
                self.assertEqual([call.args[0].full_url for call in open_url.call_args_list],
                                 [updates.MANIFEST, updates.RELEASES])

    @patch("updates.platform_id", return_value=LINUX)
    @patch("updates.https_context")
    def test_manifest_refuses_untrusted_redirect_or_invalid_package(self, _context, _platform):
        latest = release("1.0.3", LINUX, draft=False, prerelease=False)
        for url in ("http://github.com/manifest", "https://github.com.example.org/manifest"):
            with (patch("updates.urlopen", return_value=MetadataResponse(latest, url)) as open_url,
                  self.assertRaisesRegex(ValueError, "must come from GitHub")):
                updates.check_for_update("1.0.2")
            open_url.assert_called_once()
        for field, invalid in (("digest", None), ("size", True), ("state", "new"),
                               ("browser_download_url", "https://github.com/example/package")):
            invalid_manifest = release("1.0.3", LINUX, draft=False, prerelease=False)
            invalid_manifest["assets"][0][field] = invalid
            with (self.subTest(field=field),
                  patch("updates.urlopen", return_value=MetadataResponse(invalid_manifest)) as open_url,
                  self.assertRaisesRegex(ValueError, "invalid package metadata")):
                updates.check_for_update("1.0.2")
            open_url.assert_called_once()

    @patch("updates.platform_id", return_value=LINUX)
    @patch("updates.https_context")
    def test_distinguishes_rate_limited_fallback_from_forbidden(self, _context, _platform):
        for code, headers, content, expected in (
                (403, {"X-RateLimit-Remaining": "0"}, b"", updates.RateLimitedError),
                (403, {"Retry-After": "60"}, b"", updates.RateLimitedError),
                (403, {}, b'{"message": "You have exceeded a secondary rate limit."}', updates.RateLimitedError),
                (429, {}, b"", updates.RateLimitedError),
                (403, {}, b'{"message": "Forbidden"}', HTTPError)):
            responses = [http_error(updates.MANIFEST, 404), http_error(updates.RELEASES, code, headers, content)]
            with (self.subTest(code=code, headers=headers, content=content),
                  patch("updates.urlopen", side_effect=responses), self.assertRaises(expected)):
                updates.check_for_update("1.0.2")

    def test_stage_and_exchange_keeps_stable_path_and_user_data(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            program, data = root / "installed", root / "player"
            program.mkdir()
            data.mkdir()
            card = data / "memory-card"
            card.write_bytes(b"save")
            (program / "release.json").write_text(json.dumps({"version": "1.0.0", "platform": LINUX}))
            executable = program / updates.launcher_filename(LINUX)
            executable.write_bytes(b"old")
            shortcut = root / "shortcut"
            shortcut.symlink_to(program, target_is_directory=True)
            archive = root / "fixture.tar.gz"
            new_launcher = b'#!/bin/sh\nprintf ready > "$SOTC_UPDATE_READY"\n'
            with tarfile.open(archive, "w:gz") as bundle:
                for name, payload in ((executable.name, new_launcher), ("release.json", json.dumps(
                        {"version": "1.0.1", "platform": LINUX}).encode())):
                    item = tarfile.TarInfo(f"{updates.NAME}/{name}")
                    item.size, item.mode = len(payload), 0o755 if name == executable.name else 0o644
                    bundle.addfile(item, io.BytesIO(payload))
            payload = archive.read_bytes()
            update = updates.Update("1.0.1", LINUX, archive.name, "https://github.com/fixture",
                                    len(payload), hashlib.sha256(payload).hexdigest())

            with patch("updates.urlopen", return_value=DownloadResponse(payload[:-1] + bytes([payload[-1] ^ 1]))):
                with self.assertRaisesRegex(ValueError, "SHA-256"):
                    updates.stage_update(program, data, "1.0.0", update, lambda *_: None)
            self.assertEqual(list(root.glob(".sotc-update-*")), [])

            with patch("updates.urlopen", return_value=DownloadResponse(payload)):
                staged = updates.stage_update(program, data, "1.0.0", update, lambda *_: None)
            with patch("updates.subprocess.Popen", side_effect=OSError("invalid executable")):
                with self.assertRaisesRegex(OSError, "invalid executable"):
                    updates.restart_with_update(staged, program, data, "1.0.0", LINUX, root)
            self.assertEqual(executable.read_bytes(), b"old")
            with patch("updates.urlopen", return_value=DownloadResponse(payload)):
                staged = updates.stage_update(program, data, "1.0.0", update, lambda *_: None)
            (staged / executable.name).write_bytes(b"#!/bin/sh\nexit 33\n")
            with self.assertRaisesRegex(RuntimeError, "exited during startup"):
                updates.restart_with_update(staged, program, data, "1.0.0", LINUX, root)
            self.assertEqual(executable.read_bytes(), b"old")
            with patch("updates.urlopen", side_effect=lambda *_args, **_kw: DownloadResponse(payload)):
                staged = updates.stage_update(program, data, "1.0.0", update, lambda *_: None)
                stale = updates.stage_update(program, data, "1.0.0", update, lambda *_: None)
            # Keep a reference to the short-lived test process so the test
            # can reap it. The production launcher is free to stay open.
            original_popen = subprocess.Popen
            launched = []
            def launch(*args, **kwargs):
                process = original_popen(*args, **kwargs)
                launched.append(process)
                return process
            with patch("updates.subprocess.Popen", side_effect=launch):
                updates.restart_with_update(staged, program, data, "1.0.0", LINUX, root)
            self.assertEqual(launched[0].wait(timeout=2), 0)
            self.assertEqual((shortcut / executable.name).read_bytes(), new_launcher)
            with self.assertRaisesRegex(ValueError, "official portable package"):
                updates.restart_with_update(stale, program, data, "1.0.0", LINUX, root)
            self.assertTrue(os.access(executable, os.X_OK))
            self.assertEqual(card.read_bytes(), b"save")
            backup, = root.glob(".installed.previous-*")
            self.assertEqual((backup / executable.name).read_bytes(), b"old")
            self.assertEqual(list(root.glob(".sotc-update-*")), [])

    def test_rejects_archive_traversal_links_and_windows_aliases(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive = root / "unsafe.tar.gz"
            with tarfile.open(archive, "w:gz") as bundle:
                entry = tarfile.TarInfo(updates.NAME + "/linked")
                entry.type = tarfile.SYMTYPE
                entry.linkname = "../../escape"
                bundle.addfile(entry)
            with self.assertRaisesRegex(ValueError, "link"):
                updates.unpack(archive, root, LINUX)
            archive = root / "unsafe.zip"
            for path in ("../escape", updates.NAME + "/file:stream", updates.NAME + "/AUX.txt"):
                with zipfile.ZipFile(archive, "w") as bundle:
                    bundle.writestr(path, "bad")
                with self.assertRaisesRegex(ValueError, "Invalid path"):
                    updates.unpack(archive, root, WINDOWS)

    def test_rejects_packages_that_claim_portable_paths(self):
        for system, entry in ((LINUX, PORTABLE_DATA_NAME + "/nested/file"),
                              (LINUX, PORTABLE_MARKER_NAME),
                              (WINDOWS, PORTABLE_DATA_NAME.upper() + "/"),
                              (WINDOWS, PORTABLE_MARKER_NAME.upper())):
            with (self.subTest(system=system, entry=entry),
                  self.assertRaisesRegex(ValueError, "reserved portable path")):
                updates.package_path(f"{updates.NAME}/{entry}", system)


class PortableUpdateTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.program = self.root / "installed"
        self.program.mkdir()
        self.data = self.program / PORTABLE_DATA_NAME
        self.marker = self.program / PORTABLE_MARKER_NAME
        self.marker.write_text("portable\n")
        self.files = {
            "player/memory-card": b"save",
            "launcher-preferences.json": b'{"language":"pt"}',
            "imports/SCUS_974.72": b"disc",
            "builds/stable/gamecore/game": b"current cache",
            "builds/previous/gamecore/game": b"previous cache",
        }
        for name, payload in self.files.items():
            target = self.data / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(payload)
        self.data_inode = self.data.stat().st_ino
        self.launcher = updates.launcher_filename(LINUX)
        (self.program / self.launcher).write_bytes(b"old launcher")
        (self.program / "release.json").write_text(json.dumps({"version": "1.0.0", "platform": LINUX}))

    def stage(self, script):
        parent = Path(tempfile.mkdtemp(prefix=".sotc-update-", dir=self.root))
        stage = parent / updates.NAME
        stage.mkdir()
        launcher = stage / self.launcher
        launcher.write_text("#!/bin/sh\n" + script)
        launcher.chmod(0o755)
        (stage / "release.json").write_text(json.dumps({"version": "1.0.1", "platform": LINUX}))
        return stage

    def restart(self, stage, data=None, *, preserve_data_override=False):
        return updates.restart_with_update(stage, self.program, data or self.data, "1.0.0", LINUX,
                                           self.root, preserve_data_override=preserve_data_override)

    def check_profile(self, marker=True):
        if marker:
            self.assertEqual(self.marker.read_text(), "portable\n")
        else:
            self.assertFalse(self.marker.exists())
        self.assertEqual(self.data.stat().st_ino, self.data_inode)
        for name, payload in self.files.items():
            self.assertEqual((self.data / name).read_bytes(), payload)
        self.assertEqual(list(self.root.glob(".sotc-update-*")), [])

    def test_portable_update_keeps_profile_and_cache_in_original_folder(self):
        stage = self.stage(
            'test -z "${SOTC_DATA_DIR+x}" || exit 20\n'
            f'test -f "$(dirname "$0")/{PORTABLE_DATA_NAME}/player/memory-card" || exit 21\n'
            'printf ready > "$SOTC_UPDATE_READY"\n')
        original_popen = subprocess.Popen

        def keep_process(*args, **kwargs):
            process = original_popen(*args, **kwargs)
            self.addCleanup(process.wait, timeout=2)
            return process

        with (patch("updates.subprocess.Popen", side_effect=keep_process),
              patch.dict(os.environ, {"SOTC_DATA_DIR": "must-not-be-forwarded"})):
            self.restart(stage)
        self.check_profile()
        backup, = self.root.glob(".installed.previous-*")
        self.assertEqual((backup / self.launcher).read_bytes(), b"old launcher")
        self.assertFalse((backup / PORTABLE_DATA_NAME).exists())
        self.assertFalse((backup / PORTABLE_MARKER_NAME).exists())
        self.assertNotEqual((self.program / self.launcher).read_bytes(), b"old launcher")

    def test_rollback_preserves_portable_profile_even_if_the_marker_is_disabled(self):
        self.marker.unlink()
        stage = self.stage(f'printf recovery > "$(dirname "$0")/{PORTABLE_DATA_NAME}/startup-write"\nexit 20\n')
        with self.assertRaisesRegex(RuntimeError, "exited during startup"):
            self.restart(stage, data=self.root / "external")
        self.check_profile(marker=False)
        self.assertEqual((self.data / "startup-write").read_text(), "recovery")
        self.assertEqual((self.program / self.launcher).read_bytes(), b"old launcher")
        self.assertEqual(list(self.root.glob(".installed.previous-*")), [])

    def test_rolls_back_when_second_portable_entry_fails_to_move(self):
        stage = self.stage('printf ready > "$SOTC_UPDATE_READY"\n')
        original_move = updates.move_without_replacing

        def fail_marker(source, destination):
            if destination == self.marker:
                raise PermissionError("marker is open")
            return original_move(source, destination)

        with (patch("updates.move_without_replacing", side_effect=fail_marker),
              self.assertRaisesRegex(PermissionError, "marker is open")):
            self.restart(stage)
        self.check_profile()
        self.assertEqual((self.program / self.launcher).read_bytes(), b"old launcher")

    def test_rejects_staged_portable_collision_before_exchange(self):
        stage = self.stage('printf ready > "$SOTC_UPDATE_READY"\n')
        (stage / PORTABLE_MARKER_NAME).symlink_to(self.root / "missing")
        with self.assertRaisesRegex(ValueError, "reserved portable path"):
            self.restart(stage)
        self.check_profile()
        self.assertEqual((self.program / self.launcher).read_bytes(), b"old launcher")

    def test_rejects_unmanaged_data_inside_application(self):
        with self.assertRaisesRegex(ValueError, "portable data directory"):
            updates.installed_package(self.program, self.program / "custom", "1.0.0", LINUX)

    def test_preserves_explicit_nested_profile_path_when_restarting(self):
        profile = self.data / "selected"
        stage = self.stage('printf "%s" "$SOTC_DATA_DIR" > "selected-profile"\nexit 20\n')
        with self.assertRaisesRegex(RuntimeError, "exited during startup"):
            self.restart(stage, profile, preserve_data_override=True)
        self.assertEqual((self.root / "selected-profile").read_text(), str(profile))
        self.check_profile()


class HighlightTests(unittest.TestCase):
    NOTES = """## Português

- **FPS mais estável:** menos quedas no `segundo` colosso (PR #211). Medido no PC.
- **Câmera:** veja o [guia](https://example.com/guia)
- Um item sem título.
- **Terceiro:** texto.

## English

- **Steadier FPS:** fewer drops.
"""

    def test_titled_items_in_the_launcher_language(self):
        self.assertEqual(updates.release_highlights(self.NOTES, "pt", 2), [
            ("FPS mais estável", "Menos quedas no segundo colosso."), ("Câmera", "Veja o guia")])
        for name in ("en", "es", "ja"):
            self.assertEqual(updates.release_highlights(self.NOTES, name), [("Steadier FPS", "Fewer drops.")])

    def test_notes_without_titled_items(self):
        for notes in ("", "Plain text", "## Português\n- Ajustes."):
            self.assertEqual(updates.release_highlights(notes, "pt"), [])


class PreferencesTests(unittest.TestCase):
    def test_launcher_presentation_and_sound_preferences(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            defaults = language.preferences(folder)
            self.assertFalse(defaults["launcher_fullscreen"])
            self.assertTrue(defaults["ui_sounds"])
            self.assertEqual(defaults["button_prompts"], "auto")
            self.assertEqual(defaults["graphics_api"], "auto")
            self.assertEqual(defaults["pal_renderer"], "auto")
            self.assertFalse(defaults["infinite_health"])
            self.assertFalse(defaults["infinite_grip"])
            self.assertEqual(defaults["scan_mode"], "game")
            atomic_json(folder / language.PREFERENCES, {"language": "es", "button_prompts": "xbox",
                                                         "graphics_api": "opengl", "pal_renderer": "native",
                                                         "scan_mode": "progressive",
                                                         "launcher_fullscreen": True, "ui_sounds": False})
            selected = language.preferences(folder)
        self.assertEqual(selected, {"language": "es", "campaign_languages": {}, "button_prompts": "xbox",
                                        "graphics_api": "opengl", "pal_renderer": "native",
                                    "scan_mode": "progressive",
                                        "launcher_fullscreen": True, "ui_sounds": False,
                                        "infinite_health": False, "infinite_grip": False})

    def test_prompt_style_reaches_the_game_without_changing_disc_state(self):
        with tempfile.TemporaryDirectory() as directory:
            library = Library(directory)
            self.assertEqual(library.game_environment()["SOTC_BUTTON_PROMPTS"], "auto")
            atomic_json(library.directory / language.PREFERENCES, {"language": "ja", "button_prompts": "xbox"})
            self.assertEqual(library.game_environment()["SOTC_BUTTON_PROMPTS"], "xbox")
            self.assertEqual(language.preferences(library.directory)["language"], "ja")
            self.assertFalse(library.config.exists())

    def test_modes_and_assists_are_strict_and_isolated_from_game_progress(self):
        with tempfile.TemporaryDirectory() as directory:
            library = Library(directory)
            for mode in language.PROMPTS:
                atomic_json(library.directory / language.PREFERENCES,
                            {"button_prompts": mode, "infinite_health": True, "infinite_grip": False})
                env = library.game_environment()
                self.assertEqual(env["SOTC_BUTTON_PROMPTS"], mode)
                self.assertEqual(env["SOTC_INFINITE_HEALTH"], "1")
                self.assertEqual(env["SOTC_INFINITE_GRIP"], "0")
            atomic_json(library.directory / language.PREFERENCES,
                        {"button_prompts": "bad", "graphics_api": ["vulkan"],
                         "infinite_health": "true", "infinite_grip": 1})
            self.assertEqual(language.preferences(library.directory)["button_prompts"], "auto")
            self.assertEqual(language.preferences(library.directory)["graphics_api"], "auto")
            with patch.dict(os.environ, {"SOTC_INFINITE_HEALTH": "1", "SOTC_INFINITE_GRIP": "1"}):
                env = library.game_environment()
            self.assertEqual((env["SOTC_INFINITE_HEALTH"], env["SOTC_INFINITE_GRIP"]), ("0", "0"))
            self.assertFalse(library.config.exists())
            self.assertFalse(library.player_directory.exists())

    def test_catalog_placeholders_are_preserved(self):
        fields = lambda message: {field for _, field, _, _ in Formatter().parse(message) if field}
        for source, translations in language.catalog().items():
            self.assertEqual(set(translations), {"en", "es", "ja"})
            for translation in translations.values():
                self.assertTrue(translation.strip())
                self.assertEqual(fields(source), fields(translation), source)
