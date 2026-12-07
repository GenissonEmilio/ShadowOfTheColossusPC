"""Run the desktop recompiler's input helpers against Android's private disc."""

import importlib.machinery
import importlib.util
import sys


def register_extensions(directory, names):
    # Android extracts only files named lib*.so from the APK's native library
    # directory. Import extensions using their original PyInit_ names.
    for name in names:
        path = f"{directory}/libpy_{name}.so"
        loader = importlib.machinery.ExtensionFileLoader(name, path)
        spec = importlib.util.spec_from_file_location(name, path, loader=loader)
        module = importlib.util.module_from_spec(spec)
        loader.exec_module(module)
        sys.modules[name] = module


NATIVE_DIRECTORY = None
if sys.platform == "android":
    NATIVE_DIRECTORY = sys.argv.pop(1)
    register_extensions(NATIVE_DIRECTORY, ("_struct", "_bisect", "_json", "math"))

import json
import re
import runpy
from pathlib import Path
from xff import SHN_ABS, Xff

ROOT = Path(__file__).resolve().parent.parent
MODULES = ("KERNEL", "MANAGER", "GAMECORE")
BOOT = "SCUS_974.72"


def run_helper(name, arguments):
    path = ROOT / "tools" / f"{name}.py"
    original = sys.argv
    try:
        sys.argv = [str(path), *map(str, arguments)]
        runpy.run_path(str(path), run_name="__main__")
    finally:
        sys.argv = original


def prepare_boot(disc, boot, kernel, compile_boot):
    symbols = boot / "symbols.txt"
    values = sorted({(s.value, s.name) for s in kernel.symbols if s.shndx == SHN_ABS and s.name})
    symbols.write_text("".join(f"{address:08x} {name}\n" for address, name in values))
    if compile_boot:
        run_helper("funcmap_elf", [disc / BOOT, symbols, boot / "functions.csv"])
    config = (ROOT / "game" / "scus.toml").read_text()
    config = re.sub(r"^input = .*$", lambda _: "input = " + json.dumps(str(disc / BOOT)), config, flags=re.M)
    (boot / "config.toml").write_text(config)


def checked_output(work, name, filenames):
    directory = work / name
    if directory.is_symlink() or directory.resolve().parent != work:
        raise ValueError(f"Unsafe preparation directory: {directory}")
    directory.mkdir(exist_ok=True)
    for filename in filenames:
        path = directory / filename
        if path.is_symlink() or path.resolve().parent != directory:
            raise ValueError(f"Unsafe preparation output: {path}")
    return directory


def prepare_static(disc, work):
    if NATIVE_DIRECTORY is not None:
        register_extensions(NATIVE_DIRECTORY, ("_sha2",))
    import build_elf
    from reconstruct_xff import prepare_images, sha256

    images, elf_sha256 = prepare_images(disc, ROOT / "tools" / "scus-97472-layout.json")
    work = work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    boot = checked_output(work, "boot", ("config.toml", "symbols.txt"))
    stage = checked_output(work, "gamecore", ("boot_functions.csv", "config.toml", "dynamic_imm.txt",
                                             "functions.csv", "merged_entries.txt", "SOTC.elf", "symbols.txt"))
    prepare_boot(disc, boot, images[0].xff, compile_boot=False)
    build_elf.main(stage, disc / BOOT, boot / "symbols.txt", (), module_images=images)
    if sha256((stage / "SOTC.elf").read_bytes()).hexdigest() != elf_sha256:
        raise ValueError("Static GAMECORE ELF differs from the verified capture")
    return stage


def main(disc, work, stage_number, static=False):
    if not 0 <= stage_number <= len(MODULES) or static and stage_number != len(MODULES):
        raise ValueError("Unsupported preparation stage")
    boot = work / "boot"
    boot_config = boot / "config.toml"
    symbols = boot / "symbols.txt"
    stage = work / ("boot" if stage_number == 0 else MODULES[stage_number - 1].lower())
    if static:
        stage = prepare_static(disc, work)
        boot_config = stage.parent / "boot" / "config.toml"
    elif stage_number == 0:
        prepare_boot(disc, boot, Xff(disc / "KERNEL.XFF"), compile_boot=True)
    else:
        modules = [[str(disc / f"{name}.XFF"), "auto", str(work / f"{name.lower()}.bin")]
                   for name in MODULES[:stage_number]]
        run_helper("build_elf", [stage, disc / BOOT, symbols, "--modules-json", json.dumps(modules)])
    if stage_number:
        run_helper("gen_config", [stage, boot_config])
    config_path = stage / "config.toml"
    config_path.write_text(config_path.read_text().replace(
        "[general]\n", "[general]\nemit_instruction_comments = false\n", 1))


if __name__ == "__main__":
    arguments = sys.argv[1:]
    if len(arguments) != 3 and (len(arguments) != 4 or arguments[3] != "--static"):
        raise SystemExit("Usage: prepare_stage.py <disc> <work> <stage> [--static]")
    main(Path(arguments[0]), Path(arguments[1]), int(arguments[2]), static=len(arguments) == 4)
