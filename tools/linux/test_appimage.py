#!/usr/bin/env python3
"""Start a release AppImage without FUSE and verify its persistent shortcut."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    image = args.image.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    application_id = "io.github.GenissonEmilio.ShadowOfTheColossusPC"
    with tempfile.TemporaryDirectory(prefix="sotc-appimage-test-") as temporary:
        home = Path(temporary) / "home"
        home.mkdir()
        xdg = home / "data"
        env = dict(os.environ, HOME=str(home), XDG_DATA_HOME=str(xdg),
                   XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"))
        command = [image, "--appimage-extract-and-run"]
        shot = output / "settings.png"
        subprocess.run([*command, "--no-update-check", "--page", "settings", "--screenshot", shot],
                       cwd=home, env=env, check=True, timeout=120)
        with shot.open("rb") as stream:
            assert stream.read(8) == b"\x89PNG\r\n\x1a\n", shot

        subprocess.run([*command, "--install-shortcut"], cwd=home, env=env, check=True, timeout=120)
        desktop = xdg / "applications" / (application_id + ".desktop")
        fields = dict(line.split("=", 1) for line in desktop.read_text().splitlines() if "=" in line)
        assert fields["Exec"] == f'"{image}" "--appimage-extract-and-run"', fields["Exec"]
        icon = Path(fields["Icon"])
        assert icon.is_relative_to(xdg) and icon.is_file(), icon
        assert not image.with_name(image.name + ".data").exists()
        assert not image.with_name(image.name + ".portable.ini").exists()


if __name__ == "__main__":
    main()
