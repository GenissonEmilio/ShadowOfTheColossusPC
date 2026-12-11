"""Pack the original Blender arena for the Linux native renderer QA."""

import argparse
import json
import math
from pathlib import Path
import struct


MAGIC = b"BASALT02"
MAX_VERTICES = 65535
VERTEX = struct.Struct("<8f4B")
TEXTURE_ROLES = 3


def vector(values, length):
    if len(values) != length or any(type(x) not in (float, int) or not math.isfinite(x) for x in values):
        raise ValueError("Expected finite vertex or material components")
    return tuple(float(x) for x in values)


def channel(linear):
    if not 0.0 <= linear <= 1.0:
        raise ValueError("Material must be linear RGBA in [0, 1]")
    srgb = 12.92 * linear if linear <= 0.0031308 else 1.055 * linear ** (1.0 / 2.4) - 0.055
    return round(srgb * 128)


def indices(face, size):
    if (len(face) != 3 or any(type(index) is not int or not 0 <= index < size for index in face)
            or len(set(face)) != 3):
        raise ValueError("Invalid triangle index")
    return face


def normal_for(vertices):
    origin, first, second = vertices
    u = [dst - src for dst, src in zip(first, origin)]
    v = [dst - src for dst, src in zip(second, origin)]
    cross = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
    length = math.hypot(*cross)
    if length < 1e-7:
        raise ValueError("Degenerate render triangle")
    return tuple(x / length for x in cross)


def texture_role(name):
    if name.startswith("Piso"):
        return 0
    if name.startswith(("Basalto", "Marco")):
        return 1
    return 2


def uv(point, normal, role):
    x, y, z = point
    nx, ny, nz = map(abs, normal)
    metres = (4.0, 3.0, 2.0)[role]
    if ny >= max(nx, nz):
        return x / metres, z / metres
    horizontal = z if nx > nz else x
    return horizontal / metres, -y / metres


def pack(document):
    if document.get("version") != 1 or document.get("unit") != "m" or document.get("axes_from_blender") != ["X", "Z", "-Y"]:
        raise ValueError("Unsupported arena export scale or coordinate system")
    batches = [bytearray() for _ in range(TEXTURE_ROLES)]
    for mesh in document["meshes"]:
        role = texture_role(mesh["name"])
        vertices = [vector(position, 3) for position in mesh["vertices"]]
        materials = mesh["materials_rgba_linear"]
        faces = mesh["triangles"]
        if len(faces) != len(mesh["triangle_materials"]):
            raise ValueError("Expected one material index per triangle")
        for face, material_index in zip(faces, mesh["triangle_materials"]):
            if type(material_index) is not int or not 0 <= material_index < len(materials):
                raise ValueError("Invalid render material index")
            points = tuple(vertices[index] for index in indices(face, len(vertices)))
            normal = normal_for(points)
            nx, ny, nz = normal
            red, green, blue, alpha = vector(materials[material_index], 4)
            if alpha != 1.0:
                raise ValueError("The arena preview uses opaque surfaces")
            if any(not 0 <= c <= 1 for c in (red, green, blue)):
                raise ValueError("Expected linear RGB in [0, 1]")
            sun = max(0.0, nx * -0.45 + ny * 0.82 + nz * 0.35)
            color = [channel(c * (0.56 + 0.44 * sun)) for c in (red, green, blue)]
            for point in points:
                batches[role] += VERTEX.pack(*point, *normal, *uv(point, normal, role), *color, 128)
    counts = [len(batch) // VERTEX.size for batch in batches]
    if min(counts) <= 0 or sum(counts) > MAX_VERTICES:
        raise ValueError("Missing or oversized render mesh")
    return MAGIC + struct.pack("<3I", *counts) + b"".join(batches)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    contents = pack(json.loads(args.input.read_text(encoding="utf-8")))
    args.output.write_bytes(contents)


if __name__ == "__main__":
    main()
