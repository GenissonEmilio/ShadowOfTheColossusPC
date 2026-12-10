#!/usr/bin/env python3
"""Select and verify the prior stable compiler package for a launcher build."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
from urllib.error import HTTPError
from urllib.request import Request, urlopen
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import runtime_refresh as native
from compiler_recipe import RECIPE_BASE_COMMIT, RECIPE_BASE_SHA256, RECIPE_BASE_TAG, RECIPE_VERSION, VERSION
from stage_source import IGNORED_NAMES, SOURCE_DIRS, SOURCE_FILES, SUMMONING_QA
from updates import MAX_METADATA, NAME, REPOSITORY, download, https_context, release_package, release_version

TAG = re.compile(r"v[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}")
DIGEST = re.compile(r"[0-9a-f]{64}")
BUILD_ID = re.compile(r"[0-9a-f]{24}")
SYSTEMS = ("linux-x86_64", "windows-x86_64")
LINUX_WORKFLOW = ".github/workflows/linux.yml"
WINDOWS_WORKFLOW = ".github/workflows/windows.yml"
PIPELINE = "tools/desktop/pipeline.py"
RECIPE_INPUTS = {PIPELINE, "PS2Recomp/android/README.md", "tools/windows/package.py",
                 "tools/linux/test_guest_object_cache.py"}
WINDOWS_RUNTIME_SOURCES = {
    "PS2Recomp/ps2xRuntime/src/lib/native/native_renderer_gl.cpp",
    "game/overrides/sotc_native.cpp",
}


def launcher_only_path(path, system):
    if path.startswith(f"{SUMMONING_QA}/"):
        return True
    if path.startswith("tools/desktop/"):
        # The pipeline controls game recompilation and consumes these disc helpers.
        return path not in {PIPELINE, "tools/desktop/import_disc.py",
                            "tools/desktop/compile_inputs.py"}
    if path.startswith(("tests/", "docs/", ".github/workflows/")):
        return True
    if path in {"README.md", ".recomp.json", "recomplauncher.json",
                "tools/linux/reuse_compiler.py", "tools/linux/test_launcher_motion.py",
                "tools/linux/test_sotc_achievements.sh"}:
        return True
    if system == "linux-x86_64" and path.startswith("tools/windows/"):
        return True
    if system == "windows-x86_64" and path.startswith("tools/linux/"):
        return path not in {"tools/linux/stage_source.py", "tools/linux/input_tool.cpp", "tools/linux/video_tool.cpp"}
    return path in {"tools/windows/windows_bootstrap.py", "tools/windows/launcher.cpp",
                    "tools/windows/launcher.rc", "tools/windows/make_icon.py", "tools/windows/LEIA-ME.txt"}


def git(*args):
    return subprocess.check_output(["git", *args], cwd=native.ROOT, encoding="utf-8")


def windows_recipe(ref):
    """Compare the Windows kit configuration embedded in the CI workflow."""
    workflow = (git("show", f"{ref}:{WINDOWS_WORKFLOW}") if ref
                else (native.ROOT / WINDOWS_WORKFLOW).read_text(encoding="utf-8"))
    pieces = (
        r"^    runs-on: .+$",
        r"^      - uses: msys2/setup-msys2@[^\n]+\n(?:(?!^      - ).*\n)*",
        r"^      - name: Configure the native Windows build\n(?:(?!^      - ).*\n)*",
        r"^ +targets\+=\(.*\)$",
        r"^ +cmake --build build/windows .+$",
    )
    matches = [re.search(piece, workflow, re.MULTILINE) for piece in pieces]
    return tuple(match.group() for match in matches) if all(matches) else None


def changed_inputs(base, system, *, working_tree=False):
    current = () if working_tree else ("HEAD",)
    changed = git("diff", "--name-only", "--no-renames", "-z", base, *current).split("\0")
    if working_tree:
        changed += git("ls-files", "--others", "--exclude-standard", "-z").split("\0")
    inputs = [path for path in changed if path and not launcher_only_path(path, system)]
    if system == "windows-x86_64" and WINDOWS_WORKFLOW in changed:
        previous, current = windows_recipe(base), windows_recipe(None if working_tree else "HEAD")
        if previous is None or previous != current:
            inputs.append(WINDOWS_WORKFLOW)
    if system == "linux-x86_64" and LINUX_WORKFLOW in changed:
        native_run = "        run: tools/linux/build.sh\n"
        previous = git("show", f"{base}:{LINUX_WORKFLOW}")
        current = ((native.ROOT / LINUX_WORKFLOW).read_text(encoding="utf-8") if working_tree
                   else git("show", f"HEAD:{LINUX_WORKFLOW}"))
        if any(workflow.count(native_run) != 1 for workflow in (previous, current)):
            inputs.append(LINUX_WORKFLOW)
    return inputs


def corresponding_source_changes(prior, system):
    """A source-only export can be checked against the verified kit's source."""
    def inputs(root):
        for name in SOURCE_FILES:
            if (root / name).is_file() and not launcher_only_path(name, system):
                yield name
        for folder in SOURCE_DIRS:
            if launcher_only_path(folder + "/", system):
                continue
            for directory, dirs, files in os.walk(root / folder):
                dirs[:] = [name for name in dirs if name not in IGNORED_NAMES
                           and (Path(directory) / name).relative_to(root).as_posix() != SUMMONING_QA]
                for name in files:
                    path = (Path(directory) / name).relative_to(root).as_posix()
                    if name not in IGNORED_NAMES and not name.endswith(".pyc") and not launcher_only_path(path, system):
                        yield path

    def contents(path):
        if path.is_file():
            data = path.read_bytes()
            return data if b"\0" in data else data.replace(b"\r\n", b"\n")

    return [path for path in sorted(set(inputs(native.ROOT)) | set(inputs(prior)))
            if contents(native.ROOT / path) != contents(prior / path)]


def validate_native_checkout(system, prior_source=None):
    """Check the source on disk before refreshing an extracted kit locally or in CI."""
    if (native.ROOT / ".git").exists():
        inputs = changed_inputs(native.BASE_COMMIT, system, working_tree=True)
    elif prior_source is not None and prior_source.is_dir():
        inputs = corresponding_source_changes(prior_source, system)
    else:
        raise ValueError("Provide the prior kit's corresponding source for a Git-free checkout")
    if not native.supports_refresh(inputs):
        raise ValueError("Compiler checkout is outside the v1.2.29 refresh: " + ", ".join(inputs))
    return native.HOST_SOURCES <= set(inputs)


def official_release(tag):
    suffix = f"tags/{tag}" if tag else "latest"
    url = f"https://api.github.com/repos/{REPOSITORY}/releases/{suffix}"
    request = Request(url, headers={"Accept": "application/vnd.github+json", "User-Agent": f"{NAME}-compiler-ci"})
    if token := os.environ.get("GH_TOKEN"):
        request.add_unredirected_header("Authorization", f"Bearer {token}")
    try:
        with urlopen(request, timeout=20, context=https_context()) as response:
            if response.geturl() != url:
                raise ValueError("GitHub redirected the stable release metadata")
            raw = response.read(MAX_METADATA + 1)
    except HTTPError as error:
        if error.code != 404 or tag:
            raise
        error.close()
        return None
    if len(raw) > MAX_METADATA:
        raise ValueError("GitHub stable release metadata is too large")
    release = json.loads(raw)
    if (not isinstance(release, dict) or release.get("draft") is not False
            or release.get("prerelease") is not False or not isinstance(release.get("tag_name"), str)
            or (tag is not None and release["tag_name"] != tag)
            or not isinstance(release.get("assets"), list)
            or not all(isinstance(asset, dict) for asset in release["assets"])):
        raise ValueError("Invalid GitHub stable release metadata")
    return release


def archived_build_id(archive, tag, system):
    metadata = {f"{NAME}/release.json", f"{NAME}/compiler/manifest.json"}
    values = {}
    if system == "windows-x86_64":
        with zipfile.ZipFile(archive) as bundle:
            for name in sorted(metadata):
                entry = bundle.getinfo(name)
                if entry.file_size > MAX_METADATA:
                    raise ValueError(f"Archive metadata is too large: {name}")
                values[name] = json.loads(bundle.read(entry))
    else:
        with tarfile.open(archive, "r|gz") as bundle:
            for entry in bundle:
                if entry.name not in metadata:
                    continue
                if not entry.isfile() or entry.size > MAX_METADATA:
                    raise ValueError(f"Invalid archive metadata: {entry.name}")
                with bundle.extractfile(entry) as stream:
                    values[entry.name] = json.load(stream)
                if values.keys() == metadata:
                    break
    manifest = values.get(f"{NAME}/compiler/manifest.json")
    build_id = manifest.get("build_id") if isinstance(manifest, dict) else None
    if (values.get(f"{NAME}/release.json") != {"version": tag[1:], "platform": system}
            or not isinstance(build_id, str) or not BUILD_ID.fullmatch(build_id)):
        raise ValueError("Previous package version, platform or compiler build_id mismatch")
    return build_id


def select(system, archive, *, tag="", digest="", build_id="", force_build=False,
           allow_recipe_refresh=False):
    manual = bool(tag or digest or build_id)
    if manual and (force_build or not (TAG.fullmatch(tag) and DIGEST.fullmatch(digest)
                                      and BUILD_ID.fullmatch(build_id))):
        raise ValueError("Provide all three prior compiler inputs without forcing a new build")
    if force_build:
        print("New compiler build requested")
        return None
    release = official_release(tag or None)
    if release is None or not TAG.fullmatch(release["tag_name"]):
        print("No standard stable release found; building a new compiler kit")
        return None
    tag = release["tag_name"]
    package = release_package(release, release_version(tag), system, strict=True)
    if package is None:
        if manual:
            raise ValueError(f"No official {system} package in {tag}")
        print(f"No official {system} package in {tag}; building a new compiler kit")
        return None
    if manual and digest != package.sha256:
        raise ValueError("Requested SHA-256 differs from GitHub's official package digest")

    git("fetch", "--no-tags", "--depth=1", f"https://github.com/{REPOSITORY}.git", f"refs/tags/{tag}")
    inputs = changed_inputs("FETCH_HEAD", system, working_tree=True)
    refresh_runtime = (system == "windows-x86_64" and bool(WINDOWS_RUNTIME_SOURCES & set(inputs))
                       and set(inputs) <= WINDOWS_RUNTIME_SOURCES | {"tools/windows/package.py"})
    refresh_native = tag == native.BASE_TAG and native.supports_refresh(inputs)
    if refresh_native and (package.sha256 != native.BASE_SHA256[system]
                           or git("rev-parse", "FETCH_HEAD^{commit}").strip() != native.BASE_COMMIT):
        raise ValueError("Runtime refresh requires the published v1.2.29 compiler kit")
    refresh_recipe = allow_recipe_refresh and VERSION == RECIPE_VERSION and tag == RECIPE_BASE_TAG
    if refresh_recipe and (PIPELINE not in inputs or not set(inputs) <= RECIPE_INPUTS):
        raise ValueError("Compiler inputs changed outside the v1.2.26 recipe: " + ", ".join(inputs))
    if refresh_recipe and (package.sha256 != RECIPE_BASE_SHA256[system]
                           or git("rev-parse", "FETCH_HEAD^{commit}").strip() != RECIPE_BASE_COMMIT):
        raise ValueError("The recipe refresh requires the exact published v1.2.25 compiler kit")
    if inputs and not (refresh_native or refresh_runtime or refresh_recipe):
        reason = "Compiler inputs changed since " + tag + ": " + ", ".join(inputs)
        if manual:
            raise ValueError(reason)
        print(reason)
        return None

    with tempfile.TemporaryDirectory(prefix=".sotc-compiler-", dir=archive.parent) as folder:
        prior = Path(folder) / package.name
        download(package, prior, lambda _progress: None)
        previous_id = archived_build_id(prior, tag, system)
        if refresh_native and previous_id != native.BASE_IDS[system]:
            raise ValueError("Unexpected v1.2.29 runtime build_id")
        if manual and build_id != previous_id:
            raise ValueError("Requested build_id differs from the verified package manifest")
        prior.rename(archive)
    print(f"Selected {tag} {system} compiler kit {previous_id}")
    result = {"COMPILER_VERSION": tag, "COMPILER_SHA256": package.sha256, "COMPILER_BUILD_ID": previous_id}
    if refresh_native:
        result["COMPILER_REFRESH_NATIVE"] = "true"
    if refresh_native or refresh_runtime:
        result["COMPILER_REFRESH_RUNTIME"] = "true"
    if refresh_recipe:
        result["COMPILER_REFRESH_RECIPE"] = "true"
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", choices=SYSTEMS)
    parser.add_argument("archive", type=Path, nargs="?")
    parser.add_argument("--force-build", action="store_true")
    parser.add_argument("--allow-recipe-refresh", action="store_true")
    parser.add_argument("--validate-native-checkout", action="store_true")
    parser.add_argument("--prior-source", type=Path)
    args = parser.parse_args()
    if args.validate_native_checkout:
        if validate_native_checkout(args.system, args.prior_source):
            print("--refresh-base")
        return
    if args.archive is None:
        parser.error("archive is required when selecting a kit")
    prior = select(args.system, args.archive, tag=os.environ.get("COMPILER_VERSION", ""),
                   digest=os.environ.get("COMPILER_SHA256", ""), build_id=os.environ.get("COMPILER_BUILD_ID", ""),
                   force_build=args.force_build, allow_recipe_refresh=args.allow_recipe_refresh)
    with Path(os.environ["GITHUB_ENV"]).open("a", encoding="utf-8") as environment:
        for key, value in (prior or {}).items():
            environment.write(f"{key}={value}\n")


if __name__ == "__main__":
    main()
