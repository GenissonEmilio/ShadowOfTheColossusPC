"""Build the standalone controller probe shipped in the Linux kit."""
import subprocess


def build_input_tool(root, build, output):
    raylib = build / "_deps/raylib-src/src"
    subprocess.run([
        "g++", "-std=c++20", "-O2", "-static-libstdc++", "-static-libgcc",
        "-I" + str(root / "PS2Recomp/ps2xRuntime/include"),
        "-I" + str(raylib), "-I" + str(raylib / "external/glfw/include"),
        str(root / "tools/linux/input_tool.cpp"), str(next(build.rglob("libraylib.a"))),
        "-lGL", "-lX11", "-ldl", "-pthread", "-lm", "-o", str(output),
    ], check=True)
