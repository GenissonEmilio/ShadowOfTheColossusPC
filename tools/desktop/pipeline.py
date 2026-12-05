"""Local static recompilation pipeline. Generated game code stays in user data."""
from __future__ import annotations
from compile_inputs import GUEST_HEADER_LAYOUT, INCLUDE_ROOTS, file_sha256, guest_compile_inputs
from language import translate as tr
from pal_vu1 import UnsupportedManager, verified_images, write_images
import concurrent.futures
from contextlib import contextmanager
import errno
import fnmatch
import hashlib
import json
import math
import os
from pathlib import Path
import re
import runpy
import stat
import struct
import subprocess
import sys
import tempfile
import time
import threading

BOOT = "SCUS_974.72"
PAL_BOOT = "SCES_533.26"
BOOT_CONFIGS = {BOOT: "scus", PAL_BOOT: "sces"}
PAL_VU1_AOT_MODE = "aot-conservative-v1"
MODULES = ("KERNEL", "MANAGER", "GAMECORE")
STAGE_COUNT = 1 + len(MODULES)
WINDOWS = os.name == "nt"
PROCESS_FLAGS = subprocess.CREATE_NO_WINDOW if WINDOWS else 0
RAM_BYTES = 32 * 1024 * 1024
MIB = 1024 * 1024
GENERATED_HEADER_PREFIX = ('#include <stdexcept>\n'
                           '#include "ps2_runtime_macros.h"\n'
                           '#include "ps2_runtime.h"\n')
GENERATED_HEADER_PREFIX_BYTES = GENERATED_HEADER_PREFIX.encode("ascii")
LOCAL_GENERATED_HEADERS = {"ps2_recompiled_functions.h", "ps2_recompiled_stubs.h"}
VIRTUAL_COMPILER_KIT = "/sotc-compiler"
COMPILER_ENV_OVERRIDES = frozenset({
    "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "INCLUDE", "SDKROOT",
    "GCC_EXEC_PREFIX", "COMPILER_PATH", "GCC_SPECS", "CCC_OVERRIDE_OPTIONS", "CLANG_CONFIG_FILE",
    "LD_PRELOAD", "LD_AUDIT", "DYLD_INSERT_LIBRARIES", "SOURCE_DATE_EPOCH",
    "DEPENDENCIES_OUTPUT", "SUNPRO_DEPENDENCIES",
})
LINKER_ENV_OVERRIDES = COMPILER_ENV_OVERRIDES | {"LD", "LDFLAGS", "LIB", "LIBPATH", "LIBRARY_PATH",
                                                 "GNUTARGET", "LDEMULATION"}


class CompilationError(ValueError):
    """The disc passed validation but local compilation did not finish."""


class PreparationProgress(str):
    """Label, detail and position in a preparation. Still text for log callbacks."""

    def __new__(cls, title, detail, fraction):
        event = super().__new__(cls, f"{title} — {detail}")
        event.title = title
        event.detail = detail
        event.fraction = fraction
        return event


class PrecompiledHeader:
    def __init__(self, directory, *, cwd=None):
        self.path = directory / ("generated-prefix.hpp" if cwd is None else ".generated-prefix.hpp")
        self.cwd = cwd
        self.ready = None
        self.lock = threading.Lock()

    def flags(self, pipeline, compiler_flags, environment, use_clang):
        with self.lock:
            if self.ready is None:
                started = time.monotonic()
                compiled = self.path.with_suffix(".pch" if use_clang else ".hpp.gch")
                try:
                    if self.cwd is None:
                        self.path.write_text(GENERATED_HEADER_PREFIX, encoding="utf-8")
                    else:
                        self.path.unlink(missing_ok=True)
                        with self.path.open("x", encoding="utf-8", newline="\n") as stream:
                            stream.write(GENERATED_HEADER_PREFIX)
                        compiled.unlink(missing_ok=True)
                    pipeline.run([*compiler_flags, "-x", "c++-header", self.path,
                                  "-o", compiled], cwd=self.cwd, env=environment)
                    self.ready = compiled.is_file()
                except (OSError, subprocess.CalledProcessError):
                    self.ready = False
                pipeline.log_timing("precompiled-header", started, ready=self.ready)
            if self.ready:
                if use_clang:
                    return ["-include-pch", self.path.with_suffix(".pch")]
                # GCC can fall back to parsing the same headers if its PCH is
                # invalid in a child process (for example due to address layout).
                return ["-include", self.path, "-Winvalid-pch"]
            return []

    def disable(self):
        with self.lock:
            self.ready = False

    def files(self):
        return (self.path, self.path.with_suffix(".pch"), self.path.with_suffix(".hpp.gch"))


def remaining_time(seconds):
    if seconds < 60:
        return tr("{seconds} s").format(seconds=max(1, math.ceil(seconds)))
    minutes = math.ceil(seconds / 60)
    if minutes < 60:
        return tr("{minutes} min").format(minutes=minutes)
    hours, minutes = divmod(minutes, 60)
    return tr("{hours} h {minutes:02d} min").format(hours=hours, minutes=minutes)


def executable_name(name):
    return name + ".exe" if WINDOWS else name


def compiler_tool(program, name):
    return Path(program) / "compiler" / "bin" / executable_name(name)


def cgroup_memory_headroom(proc=Path("/proc/self")):
    """Return the smallest memory headroom in the process's cgroup v2 hierarchy."""
    try:
        memberships = (proc / "cgroup").read_text(errors="surrogateescape")
        mounts = (proc / "mountinfo").read_text(errors="surrogateescape")
    except OSError:
        return None
    member = next((Path(line[3:]) for line in memberships.splitlines() if line.startswith("0::/")), None)
    if member is None or ".." in member.parts:
        return None

    headroom = None
    visited = set()
    for line in mounts.splitlines():
        mount, separator, filesystem = line.partition(" - ")
        if not separator or not filesystem.startswith("cgroup2 "):
            continue
        fields = mount.split()
        if len(fields) < 5:
            continue
        root, target = (Path(re.sub(r"\\([0-7]{3})", lambda match: chr(int(match[1], 8)), field))
                        for field in fields[3:5])
        if not member.is_relative_to(root):
            continue
        group = target / member.relative_to(root)
        for directory in (group, *group.parents):
            if not directory.is_relative_to(target):
                break
            if directory in visited:
                continue
            visited.add(directory)
            limits = []
            for control in ("memory.high", "memory.max"):
                try:
                    limits.append(int((directory / control).read_text(encoding="ascii")))
                except (OSError, ValueError):
                    continue
            if not limits:
                continue
            limit = min(limits)
            try:
                current = int((directory / "memory.current").read_text(encoding="ascii"))
            except (OSError, ValueError):
                current = limit
            try:
                # Compiler inputs and completed objects can leave reclaimable
                # page cache charged to the group between preparation stages.
                inactive = next(int(line.split()[1]) for line in
                                (directory / "memory.stat").read_text(encoding="ascii").splitlines()
                                if line.startswith("inactive_file "))
                current = max(0, current - max(0, inactive))
            except (OSError, ValueError, IndexError, StopIteration):
                pass
            available = max(0, limit - current)
            headroom = available if headroom is None else min(headroom, available)
    return headroom


def available_memory():
    if WINDOWS:
        import ctypes

        class MemoryStatus(ctypes.Structure):
            _fields_ = [("length", ctypes.c_uint32), ("load", ctypes.c_uint32),
                        ("total_physical", ctypes.c_uint64), ("available_physical", ctypes.c_uint64),
                        ("total_page", ctypes.c_uint64), ("available_page", ctypes.c_uint64),
                        ("total_virtual", ctypes.c_uint64), ("available_virtual", ctypes.c_uint64),
                        ("available_extended", ctypes.c_uint64)]

        status = MemoryStatus()
        status.length = ctypes.sizeof(status)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            return status.available_physical
        return None
    try:
        with open("/proc/meminfo", encoding="ascii") as stream:
            available = next(int(line.split()[1]) * 1024 for line in stream if line.startswith("MemAvailable:"))
    except (OSError, ValueError, StopIteration):
        available = None
    headroom = cgroup_memory_headroom()
    if available is None:
        return headroom
    return available if headroom is None else min(available, headroom)


def memory_workers(available):
    return 2 if available is None else max(1, (available - 512 * MIB) // (768 * MIB))


# Relation, size, PROCESSOR_RELATIONSHIP and one x64 GROUP_AFFINITY.
WINDOWS_CORE_RECORD = struct.Struct("<II22xHQH6x")


def count_windows_cores(records, group, process_mask):
    offset = 0
    covered = 0
    cores = 0
    while offset < len(records):
        remaining = len(records) - offset
        if remaining < WINDOWS_CORE_RECORD.size:
            return None
        relation, size, group_count, mask, core_group = WINDOWS_CORE_RECORD.unpack_from(records, offset)
        if relation != 0 or group_count != 1 or not mask or not WINDOWS_CORE_RECORD.size <= size <= remaining:
            return None
        if core_group == group:
            allowed = mask & process_mask
            if allowed & covered:
                return None
            covered |= allowed
            cores += bool(allowed)
        offset += size
    return cores if cores and covered == process_mask else None


def windows_physical_cores():
    import ctypes
    from ctypes import wintypes

    if ctypes.sizeof(ctypes.c_size_t) != 8:
        return None
    try:
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        current_process = kernel.GetCurrentProcess
        group_affinity = kernel.GetProcessGroupAffinity
        affinity_mask = kernel.GetProcessAffinityMask
        query = kernel.GetLogicalProcessorInformationEx
    except (AttributeError, OSError):
        return None
    current_process.argtypes = ()
    current_process.restype = wintypes.HANDLE
    word_pointer = ctypes.POINTER(wintypes.USHORT)
    group_affinity.argtypes = (wintypes.HANDLE, word_pointer, word_pointer)
    group_affinity.restype = wintypes.BOOL
    mask_pointer = ctypes.POINTER(ctypes.c_size_t)
    affinity_mask.argtypes = (wintypes.HANDLE, mask_pointer, mask_pointer)
    affinity_mask.restype = wintypes.BOOL
    query.argtypes = (ctypes.c_int, ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD))
    query.restype = wintypes.BOOL

    process = current_process()
    groups = wintypes.USHORT(1)
    group = wintypes.USHORT()
    if not group_affinity(process, ctypes.byref(groups), ctypes.byref(group)) or groups.value != 1:
        return None
    process_mask, system_mask = ctypes.c_size_t(), ctypes.c_size_t()
    if (not affinity_mask(process, ctypes.byref(process_mask), ctypes.byref(system_mask))
            or not process_mask.value or process_mask.value & ~system_mask.value):
        return None

    relation_processor_core = 0
    error_insufficient_buffer = 122
    length = wintypes.DWORD()
    if (query(relation_processor_core, None, ctypes.byref(length))
            or ctypes.get_last_error() != error_insufficient_buffer
            or not WINDOWS_CORE_RECORD.size <= length.value <= MIB):
        return None

    buffer = ctypes.create_string_buffer(length.value)
    if not query(relation_processor_core, buffer, ctypes.byref(length)) or length.value > len(buffer):
        return None

    return count_windows_cores(buffer[:length.value], group.value, process_mask.value)


def build_workers(environment, *, clang=False):
    cpu_count = getattr(os, "process_cpu_count", os.cpu_count)() or 1
    limit = min(8, cpu_count)
    requested = environment.get("SOTC_BUILD_JOBS")
    if requested is not None:
        try:
            workers = max(1, min(limit, int(requested)))
        except ValueError:
            pass
        else:
            headroom = None if WINDOWS else cgroup_memory_headroom()
            return workers if headroom is None else min(workers, memory_workers(headroom))
    available = available_memory()
    legacy = min(limit, max(1, cpu_count - 1), memory_workers(available))
    if not WINDOWS or not clang or requested is not None or available is None or legacy == limit:
        return legacy
    physical = windows_physical_cores()
    if physical is None:
        return legacy
    # Use the lower per-worker estimate only up to the physical-core count.
    clang_memory_limit = max(1, (available - 512 * MIB) // (512 * MIB))
    return max(legacy, min(limit, max(1, cpu_count - 1), physical, clang_memory_limit))


def relative_path(path, directory):
    try:
        return Path(os.path.relpath(path, directory))
    except ValueError:
        # Windows cannot express a relative path between drives or shares.
        return Path(path)


@contextmanager
def build_lock(path):
    with path.open("a+b") as stream:
        if WINDOWS:
            import msvcrt
            if stream.tell() == 0:
                stream.write(b"\0")
                stream.flush()
            while True:
                stream.seek(0)
                try:
                    msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError as exc:
                    if exc.errno not in (errno.EACCES, errno.EDEADLK):
                        raise
                    time.sleep(.2)
        else:
            import fcntl
            fcntl.flock(stream, fcntl.LOCK_EX)
        # Closing the file releases the OS lock, including on an exception.
        yield


def check_plain_directory(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    if (not stat.S_ISDIR(info.st_mode)
            or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise ValueError(f"Expected a regular preparation directory: {path}")
    return True


def managed_directory(root, *parts):
    directory = root.resolve()
    for part in parts:
        if part in {"", ".", ".."} or Path(part).name != part:
            raise ValueError(f"Invalid preparation directory component: {part}")
        directory /= part
        if not check_plain_directory(directory):
            directory.mkdir()
    return directory


def write_cache_text(path, content):
    pending = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, mode="w", encoding="utf-8", newline="\n",
                                         delete=False) as stream:
            pending = Path(stream.name)
            stream.write(content)
        pending.replace(path)
    finally:
        if pending is not None:
            pending.unlink(missing_ok=True)


def has_local_generated_headers(directory):
    headers = [path for path in directory.iterdir() if path.suffix != ".cpp"]
    return ({path.name for path in headers} == LOCAL_GENERATED_HEADERS
            and all(path.is_file() for path in headers))


def kit_relative_argument(argument, kit_paths):
    option = next((prefix for prefix in ("--sysroot=", "-B", "-I") if argument.startswith(prefix)), "")
    path = argument[len(option):]
    for root in kit_paths:
        if path == root or path.startswith((root + "/", root + os.sep)):
            suffix = path[len(root):].replace(os.sep, "/")
            return option + VIRTUAL_COMPILER_KIT + suffix
    return argument


def object_cached(obj, stamp, expected, *, verify_object):
    try:
        if verify_object:
            for path in (obj, stamp):
                info = path.lstat()
                if (not stat.S_ISREG(info.st_mode)
                        or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
                    return False
        elif not obj.is_file() or not stamp.is_file():
            return False
        record = stamp.read_text(encoding="ascii")
        if not verify_object:
            return record in expected
        key, _, digest = record.partition("\n")
        return (key in expected and len(digest) == 64 and file_sha256(obj) == digest)
    except (OSError, UnicodeError):
        return False


def helper(source, name, arguments):
    source = Path(source).resolve()
    if name not in ("funcmap_elf", "build_elf", "gen_config", "symbols"):
        raise ValueError("Unknown pipeline helper")
    sys.path.insert(0, str(source / "tools"))
    if name == "symbols":
        from xff import Xff, SHN_ABS
        x = Xff(arguments[0])
        symbols = sorted({(s.value,s.name) for s in x.symbols if s.shndx == SHN_ABS and s.name})
        Path(arguments[1]).write_text("".join(f"{v:08x} {n}\n" for v,n in symbols))
    else:
        sys.argv = [str(source / "tools" / (name+".py")), *map(str, arguments)]
        runpy.run_path(sys.argv[0], run_name="__main__")


def compatible_build_ids(manifest):
    declared = manifest.get("compatible_build_ids")
    if not isinstance(declared, list):
        return ()
    return tuple(dict.fromkeys(build_id for build_id in declared
                               if isinstance(build_id, str) and re.fullmatch(r"[0-9a-f]{24}", build_id)
                               and build_id != manifest["build_id"]))


def build_directory(data, build_id, boot_name, compiler):
    work = data / "builds" / build_id
    if boot_name == PAL_BOOT:
        work /= "SCES-53326"
    # Keep the published Clang kit's layout and isolate GCC intermediates.
    return work if compiler == "clang" else work / "gcc"


def read_completion_stamp(path, build_id, compiler):
    try:
        record = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    # Published legacy Clang markers could omit the compiler and kit ID.
    if (isinstance(record, dict) and record.get("build_id", build_id) == build_id
            and record.get("compiler", "clang") == compiler):
        return record
    return None


class Pipeline:
    def __init__(self, program, data, environment, progress=lambda s: None, *, boot_name=BOOT):
        self.program, self.data = Path(program), Path(data)
        self.env, self.progress = environment, progress
        self.bundle = self.program / "compiler"
        self.source = self.bundle / "source"
        self.manifest = json.loads((self.bundle / "manifest.json").read_text())
        self.build_id = self.manifest["build_id"]
        self.boot_name = boot_name
        self.boot_config = BOOT_CONFIGS[boot_name]
        self.clang = self.bundle / "toolchain/bin" / executable_name("clang++")
        self.use_clang = self.clang.is_file() and self.env.get("SOTC_BUILD_CLANG") != "0"
        self.compiler = "clang" if self.use_clang else "gcc"
        self._prepared_linker = None
        self.quoted_generated_headers = False
        self.work = build_directory(self.data, self.build_id, self.boot_name, self.compiler)
        self.work.mkdir(parents=True, exist_ok=True)
        self.log = self.data / "last-prepare.log"

    def run(self, args, cwd=None, env=None, *, timeout=None):
        with self.log.open("a") as stream:
            subprocess.run(list(map(str,args)), cwd=cwd or self.work, env=env or self.env,
                           stdout=stream, stderr=subprocess.STDOUT, creationflags=PROCESS_FLAGS,
                           check=True, timeout=timeout)

    def log_timing(self, phase, started, *, timings=None, **fields):
        details = "".join(f" {name}={value}" for name, value in fields.items())
        line = f"[prepare] {phase}{details} elapsed={time.monotonic() - started:.2f}s\n"
        if timings is not None:
            timings.append(line)
        else:
            with self.log.open("a", encoding="utf-8") as stream:
                stream.write(line)

    def tool(self, name):
        return compiler_tool(self.program, name)

    def helper(self, name, args, cwd=None):
        entry = [sys.executable]
        if not getattr(sys, "frozen", False):
            if WINDOWS:
                entry += ["-X", "utf8"]
            entry.append(str(Path(__file__).with_name("main.py")))
        self.run([*entry, "--pipeline-helper", self.source, name, *args], cwd)

    def compiler_env(self):
        env = dict(self.env)
        tc = self.bundle / "toolchain"
        env["PATH"] = str(tc / "bin")+os.pathsep+env.get("PATH", "")
        if not WINDOWS:
            env["LD_LIBRARY_PATH"] = str(tc / "lib")
            env["GCC_EXEC_PREFIX"] = str(tc / "lib/gcc")+"/"
        return env

    def supports_shared_objects(self):
        declared = self.manifest.get("guest_compile_inputs")
        return (isinstance(declared, str) and re.fullmatch(r"[0-9a-f]{64}", declared) is not None
                and not any(name.upper() in COMPILER_ENV_OVERRIDES for name in self.env))

    def shared_compile_inputs(self, *, timings=None):
        if not self.supports_shared_objects():
            return None
        started = time.monotonic()
        try:
            current = guest_compile_inputs(self.bundle)
        except (OSError, ValueError):
            self.log_timing("compile-inputs", started, timings=timings, verified=False)
            return None
        self.log_timing("compile-inputs", started, timings=timings,
                        matches_package=current == self.manifest["guest_compile_inputs"], fingerprint=current)
        return current

    def verify_guest_generator(self):
        metadata = self.manifest.get("guest_generator")
        if not isinstance(metadata, dict) or metadata.get("header_layout") != GUEST_HEADER_LAYOUT:
            return False
        try:
            return file_sha256(self.tool("ps2_recomp")) == metadata.get("sha256")
        except OSError:
            return False

    def verified_guest_linker(self):
        metadata = self.manifest.get("guest_linker")
        if (not WINDOWS or not self.use_clang or not isinstance(metadata, dict)
                or metadata.get("driver") != "clang-lld"
                or any(name.upper() in LINKER_ENV_OVERRIDES for name in self.env)):
            return "gnu"
        expected = metadata.get("sha256")
        if not isinstance(expected, str) or re.fullmatch(r"[0-9a-f]{64}", expected) is None:
            return "gnu"
        try:
            digest = file_sha256(self.bundle / "toolchain/bin/ld.lld.exe")
        except OSError:
            return "gnu"
        return "clang-lld" if digest == expected else "gnu"

    def object_directory(self, name):
        if name == "gamecore" and self.use_clang:
            # A first build with the new recipe must leave the O2 objects
            # available to a previous launcher after a rollback.
            name = "gamecore-o1"
        return managed_directory(self.data, "guest-objects-v1", self.boot_config, self.compiler, name)

    def managed_stage(self, folder):
        absolute = folder.absolute()
        root = self.data.absolute()
        if not absolute.is_relative_to(root):
            # managed_directory returns canonical paths, including for an
            # 8.3 TEMP or profile root on Windows. Validate each child again.
            root = root.resolve()
        return managed_directory(root, *absolute.relative_to(root).parts)

    @contextmanager
    def shared_precompiled_headers(self):
        headers = []
        try:
            for name in ("pch-capture", "pch-final"):
                directory = self.object_directory(name)
                header = PrecompiledHeader(directory, cwd=directory)
                if any(path not in header.files() for path in directory.iterdir()):
                    with tempfile.TemporaryDirectory(dir=directory.parent, prefix=".pch-cleanup-") as previous:
                        directory.replace(Path(previous) / "headers")
                        directory.mkdir()
                headers.append(header)
            yield headers
        finally:
            for header in headers:
                for path in header.files():
                    path.unlink(missing_ok=True)

    def report_stage(self, step, detail, fraction=0.0):
        if step is None:
            self.progress(detail)
            return
        name = tr("Inicialização") if step == 1 else MODULES[step - 2]
        title = tr("Etapa {step}/{stages} · {name}").format(step=step, stages=STAGE_COUNT, name=name)
        self.progress(PreparationProgress(title, detail, (step - 1 + fraction) / STAGE_COUNT))

    def compiler_flags(self, includes, *, optimization):
        tc = self.bundle / "toolchain"
        compiler = tc / "bin" / executable_name("g++")
        use_clang = self.use_clang
        link_flags = [str(compiler)]
        if WINDOWS:
            # C headers must follow GCC's built-ins and C++ wrappers so
            # include_next in <cmath>, <cstdlib> and similar headers works.
            link_flags += ["--sysroot=" + tc.as_posix(), "-idirafter", tc.joinpath("include").as_posix(),
                           "-B" + tc.joinpath("lib").as_posix() + "/"]
        else:
            link_flags += ["--sysroot=" + str(tc / "sysroot"),
                           "-B" + str(tc / "lib/gcc/x86_64-linux-gnu/13") + "/",
                           "-nostdinc++", "-isystem", str(tc / "include/c++/13"),
                           "-isystem", str(tc / "include/x86_64-linux-gnu/c++/13"),
                           "-isystem", str(tc / "include/c++/13/backward")]
        flags = link_flags.copy()
        if use_clang:
            if WINDOWS:
                cxx = next((tc / "include/c++").glob("*/x86_64-w64-mingw32"), None)
                if cxx is None:
                    raise ValueError("The Windows compiler kit is missing its GCC C++ headers.")
                flags = [str(self.clang), "--target=x86_64-w64-windows-gnu", "--sysroot=" + tc.as_posix(),
                         "-nostdinc++", "-isystem", str(cxx.parent), "-isystem", str(cxx),
                         "-isystem", str(cxx.parent / "backward"), "-idirafter", str(tc / "include")]
            else:
                flags[0] = str(self.clang)
        flags += ["-std=c++20", optimization, "-DNDEBUG", "-msse4.1", "-fno-strict-aliasing",
                  *["-I"+str(p) for p in includes],
                  "-DPS2_RUNTIME_LOGS=1", "-DPS2X_ENABLE_IOP_RPC_TRACE=0"]
        return link_flags, flags

    def compile(self, directory, *, step=None, precompiled=None, capture=False,
                compile_directory=None, compile_inputs=None, vu1_objects=()):
        shared = compile_directory is not None
        generated = (compile_directory if shared else directory) / "output"
        # Keep the directory entries so Windows can use the sizes returned by
        # FindFirstFile instead of issuing another lookup for each source.
        try:
            with os.scandir(generated) as entries:
                sources = {entry.name: entry for entry in entries if fnmatch.fnmatch(entry.name, "*.cpp")}
        except (FileNotFoundError, NotADirectoryError, PermissionError):
            sources = {}
        cpp = sorted(generated / name for name in sources)
        if not cpp:
            raise ValueError(tr("O recompilador não produziu código."))
        tc = self.bundle / "toolchain"
        local_headers = shared and self.quoted_generated_headers and has_local_generated_headers(generated)
        includes = [self.source / path for path in INCLUDE_ROOTS]
        if not local_headers:
            includes.insert(0, generated)
        # Capture executables only run until the next module is loaded. The
        # final Clang build keeps scalar optimization without the extra O2
        # passes over the large generated control-flow graphs.
        use_clang = self.use_clang
        optimization = "-O0" if capture else "-O1" if use_clang else "-O2"
        link_flags, flags = self.compiler_flags(includes, optimization=optimization)
        flags.append("-DPS2X_VU1_TRUST_FPU=1")
        environment = self.compiler_env()
        portable_flags = None
        if shared:
            flags.append("-Werror=date-time")
            if use_clang:
                flags.append("--no-default-config")
            objects = managed_directory(compile_directory, "objects")
            if precompiled is not None and not local_headers:
                # A nonstandard output retains its own include search and PCH.
                precompiled = PrecompiledHeader(generated, cwd=compile_directory)
            compiler_environment = {name: environment.get(name) for name in
                                    ("PATH", "SystemRoot", "LC_ALL", "LC_CTYPE", "LANG", "TZ")}
            host = tuple(sys.getwindowsversion()) if WINDOWS else os.confstr("CS_GNU_LIBC_VERSION")
            parameters = ("sotc-guest-object-v1", compile_inputs, flags, str(compile_directory),
                          compiler_environment, host)
            header_keys = [hashlib.sha256(json.dumps(parameters, sort_keys=True).encode())]
            kit_paths = tuple(dict.fromkeys((str(self.bundle), self.bundle.as_posix())))
            if (use_clang and local_headers and compile_inputs == self.manifest.get("guest_compile_inputs")
                    and self.bundle.is_absolute() and all("=" not in path for path in kit_paths)):
                # The kit's bytes have already been verified. Its mount or installation
                # path is replaceable only when the object cannot embed that path.
                mapping_roots = dict.fromkeys((str(self.bundle) + os.sep, self.bundle.as_posix() + "/"))
                portable_flags = [*flags, *(f"-ffile-prefix-map={path}={VIRTUAL_COMPILER_KIT}/"
                                           for path in mapping_roots)]
                portable_arguments = [kit_relative_argument(argument, kit_paths) for argument in flags]
                # The launcher and compiler_env can both prepend the same kit
                # directory. Preserve the order and each external PATH entry.
                kit_bin = os.path.normcase(os.path.normpath(tc / "bin"))
                portable_environment = {**compiler_environment, "PATH": [
                    None if os.path.normcase(os.path.normpath(entry)) == kit_bin else entry
                    for entry in environment["PATH"].split(os.pathsep)
                ]}
                if WINDOWS:
                    portable_environment["SystemRoot"] = next(
                        (value for name, value in environment.items() if name.upper() == "SYSTEMROOT"), None)
                parameters = ("sotc-guest-object-v2-relocatable-kit", compile_inputs, portable_arguments,
                              str(compile_directory), portable_environment, host, VIRTUAL_COMPILER_KIT, len(kit_paths))
                header_keys.insert(0, hashlib.sha256(json.dumps(parameters, sort_keys=True).encode()))
            for header in sorted(generated.rglob("*")):
                if header.suffix != ".cpp" and header.is_file():
                    record = (header.relative_to(generated).as_posix(), file_sha256(header))
                    encoded = json.dumps(record).encode() + b"\n"
                    for key in header_keys:
                        key.update(encoded)
        else:
            objects = directory / "objects"
            objects.mkdir(exist_ok=True)
            header_key = hashlib.sha256(self.build_id.encode()+repr(flags).encode())
            for header in sorted(generated.glob("*.h")):
                header_key.update(header.read_bytes())
            header_keys = [header_key]
        compile_flags = portable_flags or flags
        # A smaller unity batch lets memory-capped build/QA machines compile
        # the same generated code. Per-batch content keys also cover regrouping.
        try:
            batch_size = max(1, min(32, int(self.env.get("SOTC_BUILD_BATCH_SIZE", "32"))))
        except ValueError:
            batch_size = 32
        batches = [cpp[i:i+batch_size] for i in range(0,len(cpp),batch_size)]
        failed = threading.Event()
        def batch(item):
            if failed.is_set():
                raise RuntimeError("Compilation cancelled after an earlier error")
            index, files = item
            unity = objects / f"batch-{index:04}.cpp"
            unity_text = "\n".join('#include "'+Path(os.path.relpath(f, objects)).as_posix()+'"' for f in files)+"\n"
            if not shared:
                unity.write_text(unity_text)
            obj = unity.with_suffix(".o")
            keys = [header_key.copy() for header_key in header_keys]
            matching_prefix = False
            for position, source in enumerate(files):
                content = source.read_bytes()
                record = (json.dumps((source.name, len(content))).encode() + b"\n"
                          if shared else source.name.encode())
                for key in keys:
                    key.update(record)
                    key.update(content)
                if position == 0 and precompiled is not None:
                    # Keep the first source's include order and leave special
                    # generated units with a different prefix on the usual path.
                    prefix = content[:len(GENERATED_HEADER_PREFIX) + 3].replace(b"\r\n", b"\n")
                    matching_prefix = prefix.startswith(GENERATED_HEADER_PREFIX_BYTES)
            if shared:
                encoded = unity_text.encode()
                for key in keys:
                    key.update(encoded)
                    key.update(GENERATED_HEADER_PREFIX_BYTES if matching_prefix else b"no-pch")
            stamp = obj.with_suffix(".key")
            expected = tuple(key.hexdigest() for key in keys)
            cached = object_cached(obj, stamp, expected, verify_object=shared)
            if not cached:
                # A failed compiler may truncate/replace the old object. Never
                # leave its old key behind: a later source/flag rollback could
                # otherwise reuse that partial object as the previous build.
                stamp.unlink(missing_ok=True)
                target_obj = obj.with_suffix(".pending.o") if shared else obj
                try:
                    if shared:
                        target_obj.unlink(missing_ok=True)
                        write_cache_text(unity, unity_text)
                    prefix_flags = precompiled.flags(self, compile_flags, environment, use_clang) if matching_prefix else ()
                    target = ["-c", unity, "-o", target_obj]
                    try:
                        self.run([*compile_flags, *prefix_flags, *target], cwd=compile_directory, env=environment)
                    except subprocess.CalledProcessError:
                        if not shared and not prefix_flags:
                            raise
                        if prefix_flags:
                            precompiled.disable()
                        fallback = time.monotonic()
                        # Preserve compilation for time-dependent source without
                        # publishing a reusable object from the relaxed command.
                        retry_flags = ([flag for flag in compile_flags if flag != "-Werror=date-time"]
                                       if shared else compile_flags)
                        self.run([*retry_flags, *target], cwd=compile_directory, env=environment)
                        fallback_phase = "precompiled-header-fallback" if prefix_flags else "compile-uncached-fallback"
                        self.log_timing(fallback_phase, fallback, stage=directory.name)
                        reusable = False
                    else:
                        reusable = not matching_prefix or bool(prefix_flags)
                    if shared:
                        target_obj.replace(obj)
                        if reusable:
                            write_cache_text(stamp, expected[0] + "\n" + file_sha256(obj))
                    else:
                        stamp.write_text(expected[0])
                except Exception:
                    failed.set()
                    raise
                finally:
                    if shared:
                        target_obj.unlink(missing_ok=True)
            return obj, cached

        def report_batches(done, seconds=None):
            detail = tr("{done}/{total} blocos · {system}").format(
                done=done, total=len(batches), system="Windows" if WINDOWS else "Linux")
            if done < len(batches):
                if seconds is not None:
                    eta = remaining_time(seconds)
                    template = (tr("Restante estimado: {time}") if step == STAGE_COUNT
                                else tr("Restante nesta etapa: {time}"))
                    detail += "\n" + template.format(time=eta)
                else:
                    detail += "\n" + tr("Calculando o tempo restante…")
            self.report_stage(step, detail, done / (len(batches) + 1))

        result = [None] * len(batches)
        workers = build_workers(self.env, clang=use_clang)
        started = time.monotonic()
        fresh = 0
        report_batches(0)
        order = list(range(len(batches)))
        scheduling = time.monotonic()
        try:
            weights = [max(1, sum(sources[path.name].stat().st_size for path in files)) for files in batches]
        except OSError:
            # The normal source read below still handles inaccessible files.
            weights = [1] * len(batches)
        if 1 < workers < len(batches):
            order.sort(key=weights.__getitem__, reverse=True)
            self.log_timing("batch-schedule", scheduling, stage=directory.name, sources=len(cpp))
        del sources
        remaining_weight = sum(weights)
        compiled_weight = 0
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            pending = {pool.submit(batch, (index, batches[index])): index for index in order}
            for done, future in enumerate(concurrent.futures.as_completed(pending), 1):
                obj, cached = future.result()
                index = pending[future]
                result[index] = obj
                weight = weights[index]
                remaining_weight -= weight
                if not cached:
                    fresh += 1
                    compiled_weight += weight
                if done < len(batches):
                    # Large batches run first, so throughput by batch count
                    # overstates how much work is left. Exclude cached work.
                    seconds = ((time.monotonic() - started) * remaining_weight / compiled_weight
                               if compiled_weight else None)
                    report_batches(done, seconds)
        self.log_timing("compile", started, stage=directory.name, built=fresh,
                        cached=len(batches) - fresh, workers=workers,
                        compiler=self.compiler, optimization=optimization[1:],
                        cache="relocatable" if portable_flags else "path-bound" if shared else "local")
        self.report_stage(step, tr("Montando o executável…"), len(batches) / (len(batches) + 1))
        executable = directory / executable_name("game")
        target = vu1_objects[0].parent / executable.name if vu1_objects else executable
        libs = [self.bundle / p for p in self.manifest["link_inputs"]]
        if WINDOWS:
            link = [self.bundle / "lib/utf8.o", "-Wl,--stack,8388608",
                    "-lwinmm", "-lgdi32", "-lopengl32",
                    "-lshell32", "-lole32", "-luuid", "-lws2_32"]
        else:
            link = ["-Wl,-rpath-link,"+str(self.bundle / "lib"),
                    "-Wl,-rpath-link,"+str(tc / "sysroot/usr/lib/x86_64-linux-gnu"),
                    "-Wl,-rpath-link,"+str(tc / "lib"), "-ldl", "-lm"]
        inputs = [*result, *vu1_objects, "-Wl,--whole-archive", libs[0], "-Wl,--no-whole-archive",
                  "-Wl,--start-group", *libs[1:], "-Wl,--end-group"]
        if WINDOWS:
            # CreateProcessW limits a single command line to 32767 characters.
            # GCC response files accept straight slashes, even for Windows paths.
            response = directory / "link.rsp"
            response.write_text("\n".join(f'"{a.as_posix()}"' if isinstance(a, Path) else a
                                            for a in inputs), encoding="utf-8")
            inputs = ["@" + str(response)]
        started = time.monotonic()
        linker = self._prepared_linker or self.verified_guest_linker()
        if linker == "clang-lld":
            lld = (tc / "bin/ld.lld.exe").absolute()
            link_flags = [str(self.clang), "--no-default-config", "--target=x86_64-w64-windows-gnu",
                          "-stdlib=libstdc++", "--rtlib=libgcc", "--unwindlib=libgcc", "-fuse-ld=lld",
                          "--ld-path=" + lld.as_posix(), *link_flags[1:], f"-Wl,--threads={workers}"]
        self.run([*link_flags, *inputs, "-static-libstdc++", "-static-libgcc",
                  *link, "-pthread", "-o", target], env=environment)
        if vu1_objects:
            target.replace(executable)
        self.log_timing("link", started, stage=directory.name, linker=linker)
        return executable

    def generate(self, folder, step, *, fresh):
        self.report_stage(step, tr("Gerando código para compilar…"))
        started = time.monotonic()
        output = folder / "output"
        if fresh and check_plain_directory(output):
            with tempfile.TemporaryDirectory(dir=folder, prefix=".output-") as temporary:
                output.replace(Path(temporary) / "previous-generation")
        self.run([self.tool("ps2_recomp"), folder / "config.toml"], cwd=folder)
        if fresh and not check_plain_directory(output):
            raise ValueError(tr("O recompilador não produziu código."))
        self.log_timing("generate", started, stage=folder.name)

    def compile_generated(self, folder, *, step, precompiled=None, compile_inputs=None, **options):
        if compile_inputs is None:
            return self.compile(folder, step=step, precompiled=precompiled, capture=step < STAGE_COUNT, **options)

        # Publish only after verification. The compiler must see the same paths
        # across kits, including for __FILE__.
        folder = self.managed_stage(folder)
        compile_directory = self.object_directory(folder.name)
        fresh_output = folder / "output"
        shared_output = compile_directory / "output"
        with tempfile.TemporaryDirectory(dir=compile_directory, prefix=".output-") as temporary:
            if not check_plain_directory(fresh_output):
                raise ValueError(tr("O recompilador não produziu código."))
            if check_plain_directory(shared_output):
                shared_output.replace(Path(temporary) / "previous-output")
            fresh_output.replace(shared_output)
        try:
            return self.compile(folder, step=step, precompiled=precompiled, capture=step < STAGE_COUNT,
                                compile_directory=compile_directory, compile_inputs=compile_inputs, **options)
        finally:
            if precompiled is not None:
                for name in (".generated-prefix.hpp", ".generated-prefix.pch", ".generated-prefix.hpp.gch"):
                    (shared_output / name).unlink(missing_ok=True)

    def stage(self, folder, *, step, precompiled=None, compile_inputs=None, **options):
        if compile_inputs is not None:
            folder = self.managed_stage(folder)
        self.generate(folder, step, fresh=compile_inputs is not None)
        return self.compile_generated(folder, step=step, precompiled=precompiled, compile_inputs=compile_inputs,
                                      **options)

    def capture(self, executable, disc, name):
        output = self.work / "captures" / (name.lower()+".bin")
        partial = output.with_suffix(".bin.part")
        output.parent.mkdir(exist_ok=True)
        output.unlink(missing_ok=True)
        partial.unlink(missing_ok=True)
        env = dict(self.env, PS2X_MODULE_CAPTURE="1", PS2X_DUMP_RAM_ON_MISSING=str(output),
                   PS2X_GS_HW="0", PS2X_GS_GPU="0", PS2X_MEMCARD_DIR=str(self.work / "capture-memcards"))
        if self.boot_name == PAL_BOOT:
            env.update(SOTC_NATIVE="0", PS2X_NATIVE_IOP_BOOT="0")
        started = time.monotonic()
        launch_error = None
        with self.log.open("a", encoding="utf-8") as stream:
            print(f"\n[capture] {name}: starting {executable}", file=stream, flush=True)
            try:
                with subprocess.Popen([str(executable), str(disc / self.boot_name)], cwd=self.work, env=env,
                                      stdout=stream, stderr=subprocess.STDOUT, creationflags=PROCESS_FLAGS) as process:
                    try:
                        code = process.wait(timeout=180)
                        status = f"exit {code} (0x{code & 0xffffffff:08x})" if WINDOWS else f"exit {code}"
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                        code = None
                        status = "timed out after 180 seconds"
            except OSError as exc:
                code = None
                status = f"could not start ({exc})"
                launch_error = getattr(exc, "winerror", None)
            size = output.stat().st_size if output.is_file() else 0
            print(f"\n[capture] {name}: {status}; {size}/{RAM_BYTES} bytes; "
                  f"{time.monotonic() - started:.1f}s", file=stream)
        if code == 0 and size == RAM_BYTES:
            return output
        output.unlink(missing_ok=True)
        partial.unlink(missing_ok=True)
        if WINDOWS and launch_error in (4551, 577):
            raise CompilationError(tr("O Windows bloqueou a execução do jogo compilado (erro {code}). Consulte {path}")
                                   .format(code=launch_error, path=self.log))
        raise CompilationError(tr("Não foi possível carregar {name}. Consulte {path}").format(name=name, path=self.log))

    def prepared_game(self, pal_vu1_mode):
        for build_id in (self.build_id, *compatible_build_ids(self.manifest)):
            work = build_directory(self.data, build_id, self.boot_name, self.compiler)
            final = work / "gamecore" / executable_name("game")
            stamp = work / "complete.json"
            if not final.is_file() or not stamp.is_file():
                continue
            record = read_completion_stamp(stamp, build_id, self.compiler)
            if record is None or (pal_vu1_mode is not None and record.get(
                    "pal_vu1_requested_mode", record.get("pal_vu1_mode", "interpreter")) != pal_vu1_mode):
                continue
            try:
                if record.get("sha256") == file_sha256(final):
                    return final
            except OSError:
                continue
        return None

    def prepare(self, disc):
        disc = Path(disc).resolve()
        with build_lock(self.data / ".build.lock"):
            pal_vu1 = self.boot_name == PAL_BOOT and sys.platform == "linux" and self.manifest.get("pal_vu1_aot") == 1
            images = ()
            if pal_vu1:
                try:
                    images = verified_images(disc / "MANAGER.XFF")
                except (OSError, UnsupportedManager):
                    pass
            mode = PAL_VU1_AOT_MODE if images else "interpreter"
            prepared = self.prepared_game(mode if pal_vu1 else None)
            if prepared is not None:
                self.progress(tr("Compilação já pronta. Reutilizando o cache…"))
                return prepared
            final = self.work / "gamecore" / executable_name("game")
            stamp = self.work / "complete.json"
            self.log.write_text("Local static recompilation — "+self.build_id+"\n", encoding="utf-8")
            if pal_vu1:
                with self.log.open("a", encoding="utf-8") as stream:
                    print(f"[prepare] pal-vu1-mode {mode}", file=stream)
            started = time.monotonic()
            compile_inputs = None
            quoted_headers = False
            if self.supports_shared_objects():
                timings = []
                try:
                    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as verifier:
                        inputs = verifier.submit(self.shared_compile_inputs, timings=timings)
                        try:
                            quoted_headers = self.verify_guest_generator()
                            self.generate_boot(disc, fresh=True)
                        except BaseException:
                            inputs.cancel()
                            raise
                        compile_inputs = inputs.result()
                finally:
                    # A Windows child with an inherited stdout handle may overwrite
                    # concurrent appends. Flush after its handle closes and the worker joins.
                    if timings:
                        with self.log.open("a", encoding="utf-8") as stream:
                            stream.writelines(timings)
            else:
                self.generate_boot(disc, fresh=False)
            stage_options = {"compile_inputs": compile_inputs} if compile_inputs is not None else {}
            if images:
                stage_options["vu1_images"] = images
            self.quoted_generated_headers = compile_inputs is not None and quoted_headers
            self._prepared_linker = self.verified_guest_linker()
            try:
                if self.env.get("SOTC_BUILD_PCH") == "0":
                    prepared_aot = self.prepare_stages(disc, None, **stage_options)
                elif self.quoted_generated_headers:
                    with self.shared_precompiled_headers() as (captures, final_header):
                        prepared_aot = self.prepare_stages(disc, captures, final_header, **stage_options)
                else:
                    with tempfile.TemporaryDirectory(dir=self.work, prefix=".pch-") as temporary:
                        headers = Path(temporary)
                        final_headers = headers / "final"
                        final_headers.mkdir()
                        prepared_aot = self.prepare_stages(disc, PrecompiledHeader(headers),
                                                           PrecompiledHeader(final_headers), **stage_options)
            finally:
                self._prepared_linker = None
            self.report_stage(STAGE_COUNT, tr("Verificando a compilação…"), 1.0)
            pending = stamp.with_suffix(".tmp")
            try:
                manifest = {"build_id": self.build_id, "compiler": self.compiler,
                            "sha256": file_sha256(final)}
                if pal_vu1:
                    manifest["pal_vu1_mode"] = PAL_VU1_AOT_MODE if prepared_aot else "interpreter"
                    manifest["pal_vu1_requested_mode"] = mode
                pending.write_text(json.dumps(manifest) + "\n")
                pending.replace(stamp)
            finally:
                pending.unlink(missing_ok=True)
            self.log_timing("total", started)
            return final

    def generate_boot(self, disc, *, fresh):
        self.report_stage(1, tr("Lendo os arquivos do disco…"))
        if fresh:
            boot = managed_directory(self.data, *self.work.relative_to(self.data).parts, "boot")
        else:
            boot = self.work / "boot"
            boot.mkdir(exist_ok=True)
        symbols = self.work / "symbols.txt"
        self.helper("symbols",[disc / "KERNEL.XFF",symbols])
        disc_boot = disc / self.boot_name
        self.helper("funcmap_elf",[disc_boot,symbols,boot / "functions.csv"])
        config = (self.source / "game" / (self.boot_config + ".toml")).read_text()
        boot_path = relative_path(disc_boot, boot).as_posix() if WINDOWS else str(disc_boot)
        config = re.sub(r'^input = .*$', lambda _: "input = " + json.dumps(boot_path, ensure_ascii=False),
                        config, flags=re.M)
        (boot / "config.toml").write_text(config, encoding="utf-8")
        self.generate(boot, 1, fresh=fresh)

    @contextmanager
    def pal_vu1_objects(self, executable, disc_boot, images):
        with tempfile.TemporaryDirectory(dir=self.work, prefix=".pal-vu1-") as temporary:
            workspace = Path(temporary)
            objects = []
            try:
                write_images(images, workspace / "images")
                output = workspace / "sources"
                output.mkdir()
                started = time.monotonic()
                env = dict(self.env, PS2X_VU1_GEN="images:sources", PS2X_VU1_GEN_KEEP_FLAGS="1")
                self.run([executable.resolve(), disc_boot], cwd=workspace, env=env, timeout=60)
                sources = tuple(output / f"vu1rec_{name}.cpp" for name, *_ in images)
                if not all(path.is_file() and path.stat().st_size for path in sources):
                    raise ValueError("VU1 generator did not produce all expected sources")
                self.log_timing("pal-vu1-generate", started, sources=len(sources))

                started = time.monotonic()
                includes = [self.source / path for path in INCLUDE_ROOTS]
                # Use the same strict floating-point normalization as verification.
                _, flags = self.compiler_flags(includes, optimization="-O3")
                environment = self.compiler_env()

                def compile_vu1(source):
                    obj = source.with_suffix(".o")
                    self.run([*flags, "-c", source, "-o", obj], env=environment)
                    if not obj.is_file():
                        raise ValueError(f"VU1 compiler did not produce {obj.name}")
                    return obj

                workers = min(len(sources), build_workers(self.env, clang=self.use_clang))
                with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
                    objects = list(pool.map(compile_vu1, sources))
                self.log_timing("pal-vu1-compile", started, built=len(objects), workers=workers)
            except (OSError, ValueError, subprocess.SubprocessError) as exc:
                objects.clear()
                with self.log.open("a", encoding="utf-8") as stream:
                    print(f"[prepare] pal-vu1-fallback mode=interpreter reason={exc}", file=stream)
            yield objects

    def prepare_stages(self, disc, precompiled, final_header=None, *, compile_inputs=None, vu1_images=()):
        def stage_folder(name):
            if compile_inputs is not None:
                return managed_directory(self.work, name)
            folder = self.work / name
            folder.mkdir(exist_ok=True)
            return folder

        shared = {"compile_inputs": compile_inputs} if compile_inputs is not None else {}
        boot = self.work / "boot"
        executable = self.compile_generated(boot, step=1, precompiled=precompiled, **shared)
        symbols = self.work / "symbols.txt"
        disc_boot = disc / self.boot_name
        captures = []
        prepared_aot = False
        for step, module in enumerate(MODULES, 2):
            self.report_stage(step, tr("Carregando o módulo {name}…").format(name=module))
            capture = self.capture(executable,disc,module)
            captures.append((disc / (module+'.XFF'), capture))
            folder = stage_folder(module.lower())
            specs = [[str(relative_path(xff, folder)), "auto", str(relative_path(ram, folder))]
                     for xff, ram in captures]
            self.helper("build_elf", [folder, disc_boot, symbols, "--modules-json", json.dumps(specs)], cwd=folder)
            config_args = [folder, boot / "config.toml"]
            if self.boot_name == PAL_BOOT:
                config_args.append(self.boot_config)
            self.helper("gen_config",config_args)
            if step == STAGE_COUNT and vu1_images:
                with self.pal_vu1_objects(executable, disc_boot, vu1_images) as objects:
                    self.stage(folder, step=step, precompiled=final_header, vu1_objects=objects, **shared)
                    prepared_aot = bool(objects)
            else:
                executable = self.stage(folder, step=step,
                                        precompiled=final_header if step == STAGE_COUNT else precompiled, **shared)
        return prepared_aot
