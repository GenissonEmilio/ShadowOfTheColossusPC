"""Run a test process on a separate Win32 desktop without switching to it."""
import ctypes
from ctypes import wintypes as w
import os
from pathlib import Path
import subprocess
import sys
import uuid

class StartupInfo(ctypes.Structure):
    _fields_ = [("cb", w.DWORD), ("lpReserved", w.LPWSTR), ("lpDesktop", w.LPWSTR),
                ("lpTitle", w.LPWSTR)] + [(name, w.DWORD) for name in (
                    "dwX", "dwY", "dwXSize", "dwYSize", "dwXCountChars",
                    "dwYCountChars", "dwFillAttribute", "dwFlags")] + [
                ("wShowWindow", w.WORD), ("cbReserved2", w.WORD),
                ("lpReserved2", ctypes.POINTER(ctypes.c_byte)), ("hStdInput", w.HANDLE),
                ("hStdOutput", w.HANDLE), ("hStdError", w.HANDLE)]

class ProcessInfo(ctypes.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]

user = ctypes.WinDLL("user32", use_last_error=True)
kernel = ctypes.WinDLL("kernel32", use_last_error=True)
user.CreateDesktopW.argtypes = (w.LPCWSTR, w.LPCWSTR, w.LPVOID, w.DWORD, w.DWORD, w.LPVOID)
user.CreateDesktopW.restype = w.HANDLE
user.CloseDesktop.argtypes = (w.HANDLE,)
kernel.CreateProcessW.argtypes = (w.LPCWSTR, w.LPWSTR, w.LPVOID, w.LPVOID, w.BOOL, w.DWORD,
                                w.LPVOID, w.LPCWSTR, ctypes.POINTER(StartupInfo), ctypes.POINTER(ProcessInfo))
kernel.CreateProcessW.restype = w.BOOL
kernel.WaitForSingleObject.argtypes = (w.HANDLE, w.DWORD)
kernel.WaitForSingleObject.restype = w.DWORD
kernel.GetExitCodeProcess.argtypes = (w.HANDLE, ctypes.POINTER(w.DWORD))
kernel.CloseHandle.argtypes = (w.HANDLE,)

if len(sys.argv) < 2:
    raise SystemExit("Expected an executable and its arguments")
exe = str(Path(sys.argv[1]).resolve(strict=True))
name = "SotCQA-" + uuid.uuid4().hex[:10]
desktop = user.CreateDesktopW(name, None, None, 0, 0x00C3, None)
if not desktop:
    raise ctypes.WinError(ctypes.get_last_error())
os.environ["SOTC_QA_DESKTOP"] = name
startup = StartupInfo(cb=ctypes.sizeof(StartupInfo), lpDesktop=name)
child = ProcessInfo()
cmd = ctypes.create_unicode_buffer(subprocess.list2cmdline([exe, *sys.argv[2:]]))
try:
    if not kernel.CreateProcessW(exe, cmd, None, None, False, 0x08000000,
                                 None, os.getcwd(), ctypes.byref(startup), ctypes.byref(child)):
        raise ctypes.WinError(ctypes.get_last_error())
    print(subject := f"Desktop={name} PID={child.pid}", flush=True)
    kernel.CloseHandle(child.thread)
    try:
        if kernel.WaitForSingleObject(child.process, 0xffffffff) != 0:
            raise ctypes.WinError(ctypes.get_last_error())
        status = w.DWORD()
        if not kernel.GetExitCodeProcess(child.process, ctypes.byref(status)):
            raise ctypes.WinError(ctypes.get_last_error())
        print(f"{subject} exit={status.value}", flush=True)
        raise SystemExit(status.value)
    finally:
        kernel.CloseHandle(child.process)
finally:
    user.CloseDesktop(desktop)
