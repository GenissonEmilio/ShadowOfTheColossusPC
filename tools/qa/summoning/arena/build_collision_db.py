"""Serialize the original Basalt Basin collision as a USA guest collision DB.

The caller owns the surrounding layout resource and keeps this block alive
until collision work has been flushed. Store the guest address of this block
at resource + 0x20. This file does not produce a disc XFF module.
"""

import argparse
from dataclasses import dataclass
import json
import math
from pathlib import Path
import struct


RDRAM_SIZE = 0x02000000
SCALE = 128.0
FRACTION = 32768
MAX_LEAF_FACES = 0xFF
MAX_VERTEX_ERROR_M = 0.002
FLOOR_NAME = "COL · Piso contínuo"
FLOOR_ATTRIBUTE = 0x1000
# Gaius's attack state requires Wander to stand inside his battle area.
# The sword ray separately checks the low surface class bits.
GAIUS_ARENA_ATTRIBUTE = 0x00200000
GAIUS_IMPACT_ATTRIBUTE = GAIUS_ARENA_ATTRIBUTE | 0x0C00
GAIUS_FLOOR_ATTRIBUTE = GAIUS_ARENA_ATTRIBUTE | 0x1800
SURFACE_ATTRIBUTES = {
    "gaius_impact_plate": GAIUS_IMPACT_ATTRIBUTE,
    "gaius_floor": GAIUS_FLOOR_ATTRIBUTE,
}
OPEN_EDGE = (0x8000, 0xFFFF)
Y_AXIS = 1
LOW_LEAF = 1 << 16
HIGH_LEAF = 1 << 31
HIGH_CHILD = 1 << 17


@dataclass(frozen=True)
class CollisionDB:
    data: bytes
    relocations: tuple[int, ...]

    def relocated(self, address: int) -> bytes:
        if address < 0 or address % 16 or address + len(self.data) > RDRAM_SIZE:
            raise ValueError("A base deve estar alinhada a 16 bytes e caber na RDRAM.")
        data = bytearray(self.data)
        for offset in self.relocations:
            target, = struct.unpack_from("<I", data, offset)
            struct.pack_into("<I", data, offset, address + target)
        return bytes(data)


def floor_surface(export):
    mesh, = (mesh for mesh in export["meshes"] if mesh["name"] == FLOOR_NAME)
    faces = [
        tuple(face)
        for face in mesh["triangles"]
        if all(mesh["vertices"][index][1] == 0 for index in face)
    ]
    vertex_indices = sorted({index for face in faces for index in face})
    if len(faces) != 2 or len(vertex_indices) != 4:
        raise ValueError("A superfície do piso deve conter dois triângulos e quatro vértices.")
    vertices = [tuple(mesh["vertices"][index]) for index in vertex_indices]
    face_indices = [tuple(vertex_indices.index(index) for index in face) for face in faces]
    for a, b, c in face_indices:
        ax, _, az = vertices[a]
        bx, _, bz = vertices[b]
        cx, _, cz = vertices[c]
        if (bz - az) * (cx - ax) - (bx - ax) * (cz - az) <= 0:
            raise ValueError("Os dois triângulos precisam ter a normal voltada para cima.")
    return vertices, face_indices


def full_surface(export):
    vertices, faces, attributes = [], [], []
    for mesh in export["meshes"]:
        surface = mesh.get("surface")
        if surface is not None and surface not in SURFACE_ATTRIBUTES:
            raise ValueError(f"Superfície de colisão desconhecida: {surface}")
        attribute = SURFACE_ATTRIBUTES.get(surface, FLOOR_ATTRIBUTE)
        first_vertex = len(vertices)
        for vertex in mesh["vertices"]:
            if len(vertex) != 3 or not all(math.isfinite(value) for value in vertex):
                raise ValueError("A malha contém um vértice inválido.")
            vertices.append(tuple(vertex))
        for face in mesh["triangles"]:
            if len(face) != 3 or any(
                not isinstance(index, int) or not 0 <= index < len(mesh["vertices"])
                for index in face
            ):
                raise ValueError("A malha contém uma face com índices inválidos.")
            faces.append(tuple(first_vertex + index for index in face))
            attributes.append(attribute)
    return vertices, faces, attributes


def edge_links(faces):
    edges = {}
    links = [[OPEN_EDGE] * 3 for _ in faces]
    for face_id, face in enumerate(faces):
        for edge_id, (start, end) in enumerate(zip(face, face[1:] + face[:1])):
            key = tuple(sorted((start, end)))
            matches = edges.setdefault(key, [])
            if len(matches) == 2:
                raise ValueError("A malha contém uma aresta compartilhada por mais de duas faces.")
            if matches:
                other_face, other_edge = matches[0]
                if faces[other_face][other_edge] != end:
                    raise ValueError("Duas faces percorrem a aresta compartilhada no mesmo sentido.")
                links[face_id][edge_id] = (0, other_face)
                links[other_face][other_edge] = (0, face_id)
            matches.append((face_id, edge_id))
    return links


def build_collision_db(export, *, full_mesh=False) -> CollisionDB:
    if export["unit"] != "m" or export["axes_from_blender"] != ["X", "Z", "-Y"]:
        raise ValueError("A malha requer coordenadas métricas com Y vertical.")
    if full_mesh:
        vertices, faces, face_attributes = full_surface(export)
    else:
        vertices, faces = floor_surface(export)
        face_attributes = [FLOOR_ATTRIBUTE] * len(faces)
    if not 1 <= len(faces) <= MAX_LEAF_FACES:
        raise ValueError(f"O bloco de colisão deve ter de 1 a {MAX_LEAF_FACES} faces por folha.")
    if len(vertices) > 0x10000:
        raise ValueError("O bloco de colisão excede os índices de vértice de 16 bits.")

    mid_x, mid_y, mid_z = ((min(axis) + max(axis)) / 2 for axis in zip(*vertices))
    center = (mid_x, 0.0, mid_z) if full_mesh else (mid_x, mid_y, mid_z)
    # Round the origin exactly as the guest will read it. Power-of-two scales
    # keep the independent vertical axis precise and the original Y=0 exact.
    center = struct.unpack("<3f", struct.pack("<3f", *center))
    scales = (SCALE,) * 3
    if full_mesh:
        extents = [max(abs(value - origin) for value in axis) for axis, origin in zip(zip(*vertices), center)]
        scales = tuple(math.ldexp(1.0, max(0, math.frexp(extent)[1])) for extent in extents)
    units = tuple(scale / FRACTION for scale in scales)
    compact_vertices = [
        tuple(round((point - origin) / unit) for point, origin, unit in zip(vertex, center, units))
        for vertex in vertices
    ]
    if any(not -32768 <= code <= 32767 for vertex in compact_vertices for code in vertex):
        raise ValueError("Um vértice excede a codificação compacta.")
    decoded = [
        tuple(origin + code * unit for origin, code, unit in zip(center, vertex, units))
        for vertex in compact_vertices
    ]
    precision = MAX_VERTEX_ERROR_M if full_mesh else 0
    if any(math.dist(original, result) > precision for original, result in zip(vertices, decoded)):
        raise ValueError("A codificação compacta excede a tolerância geométrica.")
    for index, (a, b, c) in enumerate(faces):
        x, y, z = (end - start for start, end in zip(compact_vertices[a], compact_vertices[b]))
        u, v, w = (end - start for start, end in zip(compact_vertices[a], compact_vertices[c]))
        if (y * w - z * v, z * u - x * w, x * v - y * u) == (0, 0, 0):
            raise ValueError(f"A face {index} é degenerada na malha quantizada.")
    adjacency = edge_links(faces)

    data = bytearray(0x40)
    relocations = []

    def append(size: int, alignment: int = 16) -> int:
        offset = (len(data) + alignment - 1) & -alignment
        data.extend(bytes(offset + size - len(data)))
        return offset

    def put(offset: int, layout: str, *values):
        struct.pack_into("<" + layout, data, offset, *values)

    def pointer(offset: int, target: int):
        put(offset, "I", target)
        relocations.append(offset)

    part = append(0x90)
    attributes = [FLOOR_ATTRIBUTE, *dict.fromkeys(value for value in face_attributes if value != FLOOR_ATTRIBUTE)]
    attribute_ids = {value: index for index, value in enumerate(attributes)}
    attribute_table = append(16 * len(attributes))
    decoder = append(32)
    vertex_data = append(6 * len(vertices))
    face_data = append(20 * len(faces))
    surface_bounds = append(8 * len(faces))
    shared_face_index = append(4, 4)
    tree = append(0x18, 4)
    ids = append(2 * len(faces), 2)
    leaves = append(8, 4)
    root = append(8, 4)

    # InitCollisionWork sizes the cache from the rigid part and the two empty
    # shared face/vertex arrays. ClipCollisionDirectCallBack dispatches version 5
    # to the same compact tree as the sphere Finder.
    put(0x00, "II", 5, 1)
    pointer(0x08, part)
    pointer(0x14, attribute_table)
    pointer(0x18, attribute_table)
    pointer(0x1C, tree)
    put(0x2C, "fI", math.ceil(max(math.dist(vertex, (0, 0, 0)) for vertex in decoded)), len(attributes))
    pointer(0x34, attribute_table)

    put(part + 0x00, "I", len(vertices))
    pointer(part + 0x04, vertex_data)
    put(part + 0x08, "BB", 1, 1)
    pointer(part + 0x0C, decoder)
    put(part + 0x10, "I", len(faces))
    pointer(part + 0x14, face_data)
    pointer(part + 0x18, surface_bounds)
    part_radius = math.ceil(max(math.dist(vertex, center) for vertex in decoded))
    put(part + 0x1C, "5f", part_radius, *center, 1.0)
    pointer(part + 0x54, shared_face_index)
    pointer(part + 0x58, face_data)
    put(part + 0x6C, "f", 1.0)

    for index, value in enumerate(attributes):
        put(attribute_table + index * 16, "4I", value, 0, 0, 0)
    put(decoder, "8f", *center, 0.0, *scales, SCALE)
    for index, vertex in enumerate(compact_vertices):
        put(vertex_data + index * 6, "3h", *vertex)

    for index, (face, material) in enumerate(zip(faces, face_attributes)):
        neighbors = tuple(value for link in adjacency[index] for value in link)
        put(face_data + index * 20, "10H", attribute_ids[material], *face, *neighbors)

        # The guest halves the unsigned radius before its 15-bit conversion.
        # Convert distances to radius units independently of the vertex scales.
        points = [compact_vertices[vertex] for vertex in face]
        encoded_center = tuple(round(sum(axis) / 3) for axis in zip(*points))
        displacements = [
            tuple((value - mid) * scale / SCALE for value, mid, scale in zip(point, encoded_center, scales))
            for point in points
        ]
        radius_units = max(math.hypot(*displacement) for displacement in displacements)
        encoded_radius = 2 * (1 + math.ceil(radius_units))
        if encoded_radius > 0xFFFF:
            raise ValueError(f"O limite da face {index} excede o raio compacto.")
        put(surface_bounds + index * 8, "3hH", *encoded_center, encoded_radius)
        put(ids + index * 2, "H", index)

    pointer(tree + 0x00, ids)
    pointer(tree + 0x04, leaves)
    pointer(tree + 0x08, root)
    put(leaves, "II", len(faces), 0)
    # All faces remain below the split. The high leaf is empty.
    split = math.ceil(max(vertex[1] for vertex in decoded)) + 1
    put(root, "fI", split, Y_AXIS | LOW_LEAF | HIGH_LEAF | HIGH_CHILD)
    return CollisionDB(bytes(data), tuple(sorted(relocations)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    storage = parser.add_mutually_exclusive_group(required=True)
    storage.add_argument("--guest-address", type=lambda value: int(value, 0))
    storage.add_argument("--relocatable", action="store_true")
    parser.add_argument("--full-mesh", action="store_true", help="Inclui todas as malhas de colisão do export.")
    parser.add_argument("--input", type=Path, default=Path(__file__).with_name("bacia-do-basalto.collision.json"))
    args = parser.parse_args()
    try:
        db = build_collision_db(json.loads(args.input.read_text(encoding="utf-8")), full_mesh=args.full_mesh)
        if args.relocatable:
            table = struct.pack(f"<{len(db.relocations)}I", *db.relocations)
            data = b"BFLOOR01" + struct.pack("<II", len(db.data), len(db.relocations)) + table + db.data
        else:
            data = db.relocated(args.guest_address)
    except (KeyError, ValueError, struct.error) as error:
        parser.error(str(error))
    args.output.write_bytes(data)


if __name__ == "__main__":
    main()
