from pathlib import Path
from PyInstaller.depend.bindepend import resolve_library_path

sdl2 = resolve_library_path("libSDL2-2.0.so.0")
if not sdl2:
    raise RuntimeError("SDL2 runtime is required for launcher controller support")

root = Path(SPECPATH).resolve().parents[2]
a = Analysis(
    [str(root / "tools/desktop/main.py")],
    pathex=[str(root / "tools/desktop")],
    # GI loads GDK dynamically; explicitly retain Wayland dependencies that
    # PyInstaller otherwise excludes as optional desktop libraries. SDL2 also
    # reaches wayland-server through libgbm, even on an X11-only test host.
    binaries=[(sdl2, "."),("/opt/libarchive/lib/libarchive.so.13", "."),
              ("/usr/lib/x86_64-linux-gnu/libwayland-client.so.0", "."),
              ("/usr/lib/x86_64-linux-gnu/libwayland-server.so.0", "."),
              ("/usr/lib/x86_64-linux-gnu/libwayland-cursor.so.0", "."),
              ("/usr/lib/x86_64-linux-gnu/libwayland-egl.so.1", ".")],
    datas=[(str(root / "PS2Recomp/ps2xRuntime/third_party/gamecontrollerdb/gamecontrollerdb.txt"), "assets"),
           (str(root / "PS2Recomp/ps2xRuntime/third_party/gamecontrollerdb/LICENSE"), "assets/SDL_GameControllerDB"),
           ("/usr/share/doc/libsdl2-2.0-0/copyright", "assets/SDL2"),(str(root / "tools/desktop/assets"), "assets"),
           (str(root / "game/achievements"), "assets/achievements"),
           ("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "assets/fonts"),
           ("/usr/share/fonts/truetype/dejavu/DejaVuSerif-Bold.ttf", "assets/fonts")],
    hiddenimports=["gi._gi_cairo", "cairo", "main"],
    excludes=["tkinter", "PIL", "pytest", "numpy"],
    hooksconfig={"gi": {"icons": ["Adwaita"], "themes": ["Adwaita"],
                         "languages": ["pt_BR", "en"], "module-versions": {"Gtk": "3.0", "Gdk": "3.0"}}},
    noarchive=False,
)
pyz = PYZ(a.pure)
exe = EXE(pyz, a.scripts, [], exclude_binaries=True, name="ShadowOfTheColossusPC",
          debug=False, bootloader_ignore_signals=False, strip=False, upx=False, console=False)
coll = COLLECT(exe, a.binaries, a.datas, strip=False, upx=False, name="ShadowOfTheColossusPC")
