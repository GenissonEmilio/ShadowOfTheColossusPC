"""Build and identify the Linux AppImage release asset."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from urllib.request import urlopen
import zipfile

from update_manifest import NAME, VERSION
from model import APPLICATION_ID


ROOT = Path(__file__).resolve().parents[3]
RUNTIME_TAG = "20251108"
RUNTIME_SHA256 = "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"
RUNTIME_SIZE = 944632
RUNTIME_MD5_OFFSET = 0xE3900  # .digest_md5 is populated by appimagetool
RUNTIME_MD5_SIZE = 16
RUNTIME_BASE = "https://github.com/AppImage/type2-runtime"
TOOL_URL = "https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage"
TOOL_SHA256 = "ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"
SOURCE_COMMIT = "dd6cebedcbddde9c82f89b011e8e1d40b6e43868"
FUSE_URL = "https://github.com/libfuse/libfuse/releases/download/fuse-3.15.0/fuse-3.15.0.tar.xz"
FUSE_SHA256 = "70589cfd5e1cff7ccd6ac91c86c01be340b227285c5e200baa284e401eea2ca0"
SQUASHFUSE_URL = "https://github.com/vasi/squashfuse/archive/0.5.2.tar.gz"
SQUASHFUSE_SHA256 = "db0238c5981dabbd80ee09ae15387f390091668ca060a7bc38047912491443d3"


def fetch(url, destination, digest):
    with urlopen(url, timeout=60) as response, destination.open("wb") as output:
        shutil.copyfileobj(response, output)
    with destination.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != digest:
            raise ValueError(f"SHA-256 mismatch for {url}")


def stage_appdir(package, appdir):
    shutil.copytree(package, appdir, symlinks=True)
    (appdir / "AppRun").write_text(
        '#!/bin/sh\n'
        'exec "$(dirname -- "$0")/ShadowOfTheColossusPC" "$@"\n',
        encoding="utf-8",
    )
    (appdir / "AppRun").chmod(0o755)
    (appdir / f"{APPLICATION_ID}.desktop").write_text(
        "[Desktop Entry]\nType=Application\nName=Shadow of the Colossus PC\n"
        "Exec=ShadowOfTheColossusPC\nTerminal=false\nCategories=Game;ActionGame;\n"
        f"Icon={APPLICATION_ID}\nStartupWMClass=shadow-of-the-colossus-pc\n",
        encoding="utf-8",
    )
    (appdir / f"{APPLICATION_ID}.png").symlink_to("_internal/assets/icon.png")


def include_runtime_sources(appdir):
    directory = appdir / "licenses" / "appimage"
    directory.mkdir(parents=True)
    runtime_source = directory / "type2-runtime.zip"
    fetch(f"https://codeload.github.com/AppImage/type2-runtime/zip/{SOURCE_COMMIT}", runtime_source,
          "a45059d06873622981c8c954bd2fc3c8605b487c7f8c85b532f1cf0c8c3aca62")
    with zipfile.ZipFile(runtime_source) as archive:
        (directory / "LICENSE").write_bytes(archive.read(f"type2-runtime-{SOURCE_COMMIT}/LICENSE"))
    fetch(FUSE_URL, directory / "fuse-3.15.0.tar.xz", FUSE_SHA256)
    fetch(SQUASHFUSE_URL, directory / "squashfuse-0.5.2.tar.gz", SQUASHFUSE_SHA256)
    (directory / "SOURCE.txt").write_text(
        f"AppImage runtime {RUNTIME_TAG} ({SOURCE_COMMIT})\n"
        f"Upstream: {RUNTIME_BASE}\n"
        "The runtime archive includes BUILD.md, build scripts and the patch for libfuse.\n"
        "The adjacent libfuse and squashfuse archives are the versions used by those scripts.\n",
        encoding="utf-8",
    )


def package_appimage(dist):
    package = dist / NAME
    try:
        metadata = json.loads((package / "release.json").read_bytes())
    except FileNotFoundError:
        raise FileNotFoundError("Run package_linux.py before building the AppImage") from None
    if metadata != {"version": VERSION, "platform": "linux-x86_64"}:
        raise ValueError("The Linux package metadata does not match this version")
    destination = dist / f"{NAME}-{VERSION}-linux-x86_64.AppImage"
    with tempfile.TemporaryDirectory(prefix=".appimage-", dir=dist) as temporary:
        work = Path(temporary)
        tool, runtime = work / "appimagetool", work / "runtime"
        fetch(TOOL_URL, tool, TOOL_SHA256)
        fetch(f"{RUNTIME_BASE}/releases/download/{RUNTIME_TAG}/runtime-x86_64", runtime, RUNTIME_SHA256)
        tool.chmod(0o755)
        appdir = work / "SotC.AppDir"
        stage_appdir(package, appdir)
        include_runtime_sources(appdir)
        image = work / destination.name
        subprocess.run(
            [str(tool), "--no-appstream", "--comp", "zstd", "--runtime-file", str(runtime),
             "--mksquashfs-opt=-processors", "--mksquashfs-opt=2",
             "--mksquashfs-opt=-mem", "--mksquashfs-opt=512M",
             str(appdir), str(image)],
            env=dict(os.environ, ARCH="x86_64", APPIMAGE_EXTRACT_AND_RUN="1"), check=True,
        )
        with image.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        sidecar = work / (destination.name + ".sha256")
        sidecar.write_text(f"{digest}  {destination.name}\n", encoding="utf-8")
        image.replace(destination)
        sidecar.replace(destination.with_name(sidecar.name))
    print(destination, digest)


if __name__ == "__main__":
    if not shutil.which("mksquashfs"):
        sys.exit("Install squashfs-tools before building the AppImage")
    package_appimage(ROOT / "dist")
