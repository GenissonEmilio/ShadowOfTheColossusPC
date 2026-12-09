import json
import os
from pathlib import Path
import subprocess
import sys

kit = Path(sys.argv[1]).resolve()
objects = Path(sys.argv[2]).resolve()
output = Path(sys.argv[3]).resolve()
tools = kit / "toolchain"
obj = sorted(objects.glob("batch-*.o"))
if not obj or not all((item.stat().st_size > 0) for item in obj):
    raise SystemExit("No complete set of guest objects")
manifest = json.loads((kit / "manifest.json").read_text())
libraries = [kit / item for item in manifest["link_inputs"]]
if not all(path.is_file() for path in libraries) or libraries[0].name != "libbase.a":
    raise SystemExit("Incomplete compiler kit")
environment = dict(os.environ, LD_LIBRARY_PATH=str(tools / "lib"),
                   PATH=str(tools/"bin")+os.pathsep+os.environ["PATH"],
                   GCC_EXEC_PREFIX=str(tools / "lib/gcc")+"/")
subprocess.run(
    [str(tools / "bin/g++"), "--sysroot="+str(tools/"sysroot"),
     "-B"+str(tools/"lib/gcc/x86_64-linux-gnu/13")+"/",
     *obj, *sys.argv[4:], "-Wl,--whole-archive", libraries[0], "-Wl,--no-whole-archive",
     "-Wl,--start-group", *libraries[1:], "-Wl,--end-group",
     "-Wl,-rpath-link,"+str(kit/"lib"),
     "-Wl,-rpath-link,"+str(tools/"sysroot/usr/lib/x86_64-linux-gnu"),
     "-Wl,-rpath-link,"+str(tools/"lib"),
     "-static-libstdc++", "-static-libgcc", "-ldl", "-lm", "-pthread", "-o", str(output)],
    env=environment, check=True)
print(f"Relinked {len(obj)} guest objects with runtime build {manifest['build_id']}", flush=True)
