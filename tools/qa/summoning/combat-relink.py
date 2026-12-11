import os
from pathlib import Path
import shutil
import subprocess
import sys

qa = Path(__file__).resolve().parent
source = qa / 'source'
reference = Path(os.environ.get("SOTC_QA_COMPILER", qa / 'combat-kit/ShadowOfTheColossusPC/compiler')).resolve()
tc = reference / 'toolchain'
iop = source / 'PS2Recomp/ps2xIOP/include'
runtime = source / 'PS2Recomp/ps2xRuntime'
overrides = source / 'game/overrides'
original = overrides / 'sotc_overrides.cpp'
units = [runtime / 'src/main.cpp', *sorted(overrides.glob('*.cpp'))]
member = f'base-{units.index(original)}.o'
assert member in subprocess.check_output(['ar', 't', reference / 'lib/libbase.a'], text=True).splitlines()
objects = Path(os.environ["SOTC_QA_OBJECTS"]).expanduser().resolve()
assert len(list(objects.glob('batch-*.o'))) == 284
linker = qa / 'relink.py'
environment = dict(os.environ, LD_LIBRARY_PATH=str(tc / 'lib'),
                   PATH=str(tc / 'bin') + os.pathsep + os.environ['PATH'],
                   GCC_EXEC_PREFIX=str(tc / 'lib/gcc') + '/')
flags = [str(tc / 'bin/g++'), f'--sysroot={tc / "sysroot"}',
         f'-B{tc / "lib/gcc/x86_64-linux-gnu/13"}/', '-nostdinc++']
for header in ('include/c++/13', 'include/x86_64-linux-gnu/c++/13', 'include/c++/13/backward'):
    flags.extend(('-isystem', str(tc / header)))
flags.extend(('-std=c++20', '-O2', '-DNDEBUG', '-msse4.1', '-fno-strict-aliasing',
              '-DPS2_RUNTIME_LOGS=1', '-DPS2X_ENABLE_IOP_RPC_TRACE=0', '-DPS2X_VU1_TRUST_FPU=1',
              '-I'+str(runtime/'include'), '-I'+str(iop), '-I'+str(reference/'source/raylib'),
              '-iquote', str(overrides)))
bacia = sys.argv[1:] == ["--bacia"]

def link(kit, name, *extra):
    subprocess.run([sys.executable, linker, kit, objects, qa / name, *extra], check=True)


def link_reference(item, target):
    if target.is_symlink():
        if target.resolve() == item.resolve():
            return
        target.unlink()
    target.symlink_to(item)


scratch = qa / 'combat-work'
kit = scratch / 'compiler'
(kit / 'lib').mkdir(parents=True, exist_ok=True)
for item in reference.iterdir():
    if item.name != 'lib':
        link_reference(item, kit / item.name)
for item in (reference / 'lib').iterdir():
    target = kit / 'lib' / item.name
    if item.name in ('libbase.a', 'libps2_runtime.a'):
        replacement = target.with_suffix('.qa-copy')
        shutil.copy2(item, replacement)
        replacement.replace(target)
    else:
        link_reference(item, target)
unit = scratch / original.name
probe_source = original.read_text().replace(
    '#include "sotc_free_roam.h"',
    '#include "sotc_free_roam.h"\n#include "temple_probe.h"')
if bacia:
    probe_source = '#define SOTC_QA_BACIA_BUILD 1\n' + probe_source
probe_source = probe_source.replace(
    'sotc_achievements::install<sotc_achievements::usa>(runtime);',
    'sotc_achievements::install<sotc_achievements::usa>(runtime);\n        temple_probe::install(runtime);')
unit.write_text(probe_source)
obj = scratch / member
subprocess.run([*flags, '-c', unit, '-o', obj], env=environment, check=True)
subprocess.run(['ar', 'r', kit/'lib/libbase.a', obj], check=True)
if bacia:
    entry = scratch / 'base-0.o'
    subprocess.run([*flags, '-c', units[0], '-o', entry], env=environment, check=True)
    subprocess.run(['ar', 'r', kit/'lib/libbase.a', entry], check=True)
    menu = scratch / 'host_menu.cpp.o'
    subprocess.run([*flags, '-DPS2X_DESKTOP_VIDEO', '-c', runtime/'src/lib/host_menu.cpp', '-o', menu],
                   env=environment, check=True)
    subprocess.run(['ar', 'r', kit/'lib/libps2_runtime.a', menu], check=True)
    native = overrides / "sotc_native.cpp"
    native_member = f"base-{units.index(native)}.o"
    native_unit = scratch / native.name
    body = native.read_text()
    anchor = "        if (check)\n            modelDispCheck(rdram, ctx, runtime, instance, model);"
    assert body.count(anchor) == 1
    body = '#include "../arena/native_preview.h"\n' + body.replace(
        anchor,
        "        const bool baciaLegacyTerrain = bacia_qa::isLegacyTerrain(model);\n"
        "        if (!g_palNativeCompare)\n"
        "            g_frameDraws += bacia_qa::draw(g_frame, ps2_stats::vblanks.load(std::memory_order_relaxed), camera);\n"
        + anchor,
    )
    texture_anchor = "        const uint32_t pixelBytes = psm == 0x00u ? width * height * 4u :"
    assert body.count(texture_anchor) == 1
    body = body.replace(
        texture_anchor,
        "        if (!g_palNativeCompare)\n"
        "            bacia_qa::observeTexture(g_ram, header, width, height, [&](auto &pixels, uint32_t &levels) {\n"
        "                TexSource source;\n"
        "                return texSource(header, source) && decodeTexture(source, pixels, levels);\n"
        "            });\n" + texture_anchor,
    )
    layer_anchor = "            const uint32_t layer = surfaceLayer(header, s, fading);"
    assert body.count(layer_anchor) == 1
    body = body.replace(
        layer_anchor,
        layer_anchor + "\n            if (baciaLegacyTerrain && layer > 1u)\n                continue;",
    )
    native_unit.write_text(body)
    native_obj = scratch / native_member
    subprocess.run([*flags, '-c', native_unit, '-o', native_obj], env=environment, check=True)
    subprocess.run(['ar', 'r', kit/'lib/libbase.a', native_obj], check=True)
live_pad = scratch / 'live_pad.o'
subprocess.run([*flags, '-c', scratch / 'live_pad.cpp', '-o', live_pad], env=environment, check=True)
link(kit, 'bacia-usa' if bacia else 'combat-usa', live_pad,
     '-Wl,--wrap=_ZN12PSPadBackend9readStateEiiPhm')
