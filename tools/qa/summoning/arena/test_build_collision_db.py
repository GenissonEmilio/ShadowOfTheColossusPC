import json
import math
from pathlib import Path
import struct
import unittest

from build_collision_db import build_collision_db


class CollisionDBTest(unittest.TestCase):
    def setUp(self):
        base = Path(__file__).with_name("bacia-do-basalto.collision.json")
        self.export = json.loads(base.read_text(encoding="utf-8"))
        self.db = build_collision_db(self.export)
        self.address = 0x1702000
        self.blob = self.db.relocated(self.address)

    def read(self, fmt, offset):
        return struct.unpack_from("<" + fmt, self.blob, offset)

    def pointer(self, offset):
        return self.read("I", offset)[0] - self.address

    def test_relocations_preserve_non_pointer_bytes(self):
        other = self.db.relocated(0x1200000)
        for offset in range(0, len(self.blob), 4):
            current, = self.read("I", offset)
            relocated, = struct.unpack_from("<I", other, offset)
            if offset in self.db.relocations:
                self.assertIn(current - self.address, range(0, len(self.blob)))
                self.assertEqual(current - relocated, self.address - 0x1200000)
            else:
                self.assertEqual(current, relocated)
        for invalid in (-16, 1, 0x2000000):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                self.db.relocated(invalid)

    def test_tree_faces_and_conservative_bounds(self):
        self.assertEqual(self.read("II", 0), (5, 1))
        part, tree = self.pointer(8), self.pointer(0x1C)
        self.assertEqual(self.read("IBB", part + 4)[1:], (1, 1))
        self.assertEqual(self.read("I", part + 0x10), (2,))
        self.assertEqual(self.read("I", self.pointer(0x34)), (0x1000,))
        vertices, faces = self.pointer(part + 4), self.pointer(part + 0x14)
        decoder, bounds = self.pointer(part + 0x0C), self.pointer(part + 0x18)
        ids, leaves, nodes = (self.pointer(tree + offset) for offset in (0, 4, 8))
        self.assertEqual(self.read("H", ids), (0,))
        self.assertEqual(self.read("H", ids + 2), (1,))
        self.assertEqual(self.read("II", leaves), (2, 0))
        self.assertEqual(self.read("fI", nodes), (1.0, 0x80030001))

        origin = self.read("3f", decoder)
        scale = self.read("4f", decoder + 16)
        surface = []
        for index in range(2):
            material, a, b, c, *edges = self.read("10H", faces + index * 20)
            self.assertEqual(material, 0)
            links = list(zip(edges[::2], edges[1::2]))
            self.assertCountEqual(links, [(0, 1 - index), (0x8000, 0xFFFF), (0x8000, 0xFFFF)])
            center = self.read("3hH", bounds + index * 8)
            limit = (center[3] >> 1) * scale[3] / 32768
            points = []
            for vertex in (a, b, c):
                coordinates = self.read("3h", vertices + 6 * vertex)
                displacement = [(value - mid) * factor / 32768 for value, mid, factor in zip(coordinates, center, scale)]
                self.assertLess(math.hypot(*displacement), limit)
                points.append(tuple(start + value * factor / 32768 for start, value, factor in zip(origin, coordinates, scale)))
            surface.append(points)
        self.assertCountEqual(
            {point for face in surface for point in face},
            {(-40, 0, -44), (40, 0, -44), (-40, 0, 37), (40, 0, 37)},
        )
        spawns = Path(__file__).with_name("bacia-do-basalto.spawns.json")
        markers = json.loads(spawns.read_text(encoding="utf-8"))["markers"]
        for name in ("spawn_player", "spawn_colossus"):
            marker, = (marker for marker in markers if marker["name"] == name)
            x, y, z = [row[3] for row in marker["transform"][:3]]
            self.assertEqual(y, 0)
            self.assertTrue(any(self.contains_xz(face, x, z) for face in surface), name)

    def test_full_mesh_preserves_faces_and_links_within_each_mesh(self):
        self.blob = build_collision_db(self.export, full_mesh=True).relocated(self.address)
        self.assertEqual(self.read("II", 0), (5, 1))
        part, tree = self.pointer(8), self.pointer(0x1C)
        self.assertEqual(self.read("I", part), (152,))
        self.assertEqual(self.read("I", part + 0x10), (228,))
        self.assertEqual(self.read("II", self.pointer(tree + 4)), (228, 0))
        self.assertEqual(self.read("228H", self.pointer(tree)), tuple(range(228)))
        split, _ = self.read("fI", self.pointer(tree + 8))
        vertex_data = self.pointer(part + 4)
        face_data = self.pointer(part + 0x14)
        decoder = self.pointer(part + 0x0C)
        bounds = self.pointer(part + 0x18)
        origin = self.read("3f", decoder)
        scales = self.read("4f", decoder + 16)
        first_vertex = first_face = 0
        decoded = []
        for mesh in self.export["meshes"]:
            for offset, expected in enumerate(mesh["vertices"]):
                vertex = self.read("3h", vertex_data + 6 * (first_vertex + offset))
                world = tuple(center + code * scale / 32768 for center, code, scale in zip(origin, vertex, scales))
                self.assertLessEqual(math.dist(world, expected), 0.002)
                self.assertLess(world[1], split)
                decoded.append(world)
            for offset, face in enumerate(mesh["triangles"]):
                face_id = first_face + offset
                material, a, b, c, *links = self.read("10H", face_data + 20 * face_id)
                self.assertEqual((material, a, b, c), (0, *(first_vertex + vertex for vertex in face)))
                center = self.read("3hH", bounds + 8 * face_id)
                world_center = tuple(start + code * scale / 32768 for start, code, scale in zip(origin, center, scales))
                radius = (center[3] >> 1) * scales[3] / 32768
                for vertex in (a, b, c):
                    self.assertLess(math.dist(decoded[vertex], world_center), radius)
                for (start, end), (flag, neighbor) in zip(((a, b), (b, c), (c, a)), zip(links[::2], links[1::2])):
                    self.assertEqual(flag, 0)
                    self.assertIn(neighbor, range(first_face, first_face + len(mesh["triangles"])))
                    _, u, v, w, *back_links = self.read("10H", face_data + 20 * neighbor)
                    back_edge = ((u, v), (v, w), (w, u)).index((end, start))
                    self.assertEqual(back_links[2 * back_edge:2 * back_edge + 2], [0, face_id])
            first_vertex += len(mesh["vertices"])
            first_face += len(mesh["triangles"])

    def test_rejects_leaf_overflow_and_quantized_degenerate_face(self):
        mesh = self.export["meshes"][0]
        self.export["meshes"] = [mesh] * 22
        with self.assertRaisesRegex(ValueError, "255 faces"):
            build_collision_db(self.export, full_mesh=True)
        self.export["meshes"] = [
            {"vertices": [[0, 0, 0], [0.000001, 0, 0], [1, 0, 0.000001]], "triangles": [[0, 1, 2]]},
        ]
        with self.assertRaisesRegex(ValueError, "degenerada"):
            build_collision_db(self.export, full_mesh=True)

    def test_impact_plate_and_support_have_distinct_attributes(self):
        platform = next(mesh for mesh in self.export["meshes"] if mesh["name"] == "COL · Piso contínuo")
        platform["surface"] = "gaius_floor"
        self.export["meshes"].append({
            "name": "COL · Disco de impacto",
            "surface": "gaius_impact_plate",
            "vertices": [[-4, 0.22, 4], [4, 0.22, 4], [0, 0.22, -4]],
            "triangles": [[0, 1, 2]],
        })
        self.blob = build_collision_db(self.export, full_mesh=True).relocated(self.address)
        attributes = self.pointer(0x34)
        self.assertEqual(self.read("I", 0x30), (3,))
        self.assertEqual(self.read("I", attributes), (0x1000,))
        self.assertEqual(self.read("I", attributes + 16), (0x00201800,))
        self.assertEqual(self.read("I", attributes + 32), (0x00200C00,))
        part = self.pointer(8)
        faces = self.pointer(part + 0x14)
        first_floor_face = sum(len(mesh["triangles"]) for mesh in
                               self.export["meshes"][:self.export["meshes"].index(platform)])
        self.assertEqual(self.read("H", faces + 20 * first_floor_face), (1,))
        self.assertEqual(self.read("H", faces), (0,))
        self.assertEqual(self.read("H", faces + 20 * 228), (2,))

    @staticmethod
    def contains_xz(face, x, z):
        edges = zip(face, face[1:] + face[:1])
        return all((bz - az) * (x - ax) - (bx - ax) * (z - az) >= 0
                   for (ax, _, az), (bx, _, bz) in edges)


if __name__ == "__main__":
    unittest.main()
