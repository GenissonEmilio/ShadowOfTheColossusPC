"""Gera a arena original e a prévia rasterizada em CPU.

Execute: flatpak run org.blender.Blender -b -t 2 --python gerar_arena.py
A cena usa metros e Z para cima. As cores são lineares no .blend e sRGB no PNG.
"""

import argparse
import math
from pathlib import Path
import random
import struct
import sys
import zlib

import bpy
from mathutils import Vector
from mathutils.bvhtree import BVHTree


SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))
from arena_profiles import PROFILES


def options():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--colossus', choices=PROFILES, default='gaius')
    parser.add_argument('--output-dir', type=Path)
    parser.add_argument('--export', action='store_true', help='Export the three JSON streams after saving the scene.')
    parser.add_argument('--no-preview', action='store_true')
    return parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])


OPTIONS = options()
PROFILE = PROFILES[OPTIONS.colossus]
BASELINE = OPTIONS.colossus == 'gaius'
OUT = OPTIONS.output_dir or SCRIPT_DIR
STEM = 'bacia-do-basalto' if BASELINE else f'bacia-do-basalto-{OPTIONS.colossus}'
SX, SY = PROFILE.scale
RNG = random.Random(92)
SCREEN = (400, 225)
STONE = [(84, 92, 104), (101, 110, 115), (121, 121, 124), (61, 73, 89)]
SAND = [(150, 129, 106), (164, 138, 112), (157, 133, 110), (174, 145, 115)]
RUST = (161, 66, 41)
PALE = (211, 171, 119)
SKY_TOP = (65, 79, 104)
SKY_BOTTOM = (209, 161, 133)
CAMERA_POS = (57 * SX, -75 * SY, 47 * max(SX, SY))
CAMERA_TARGET = (0, 6 * SY, 3)
CAMERA_SCALE = 104.0 * max(SX, SY)

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.unit_settings.system = 'METRIC'
scene.unit_settings.scale_length = 1.0
scene.unit_settings.length_unit = 'METERS'
scene.render.resolution_x, scene.render.resolution_y = SCREEN
scene.render.resolution_percentage = 100
scene.view_settings.view_transform = 'Standard'
scene['arena'] = 'Bacia do Basalto'
scene['status'] = 'Blockout original para integração futura'
scene['units'] = '1 unidade Blender = 1 metro, eixo vertical Z'
scene['playfield_m'] = f'{61.5 * SX:g} × {51.5 * SY:g} entre as faces internas das muralhas'
scene['colossus'] = OPTIONS.colossus
scene['colossus_id'] = PROFILE.boss_id
scene['native_mechanics'] = PROFILE.native_mechanics


def collection(name):
    result = bpy.data.collections.new(name)
    scene.collection.children.link(result)
    return result


render = collection('Render')
collision = collection('Collision')
spawns = collection('Spawns')
collision.hide_render = True
spawns.hide_render = True
faces_for_preview = []
materials = {}


def material(color):
    if color in materials:
        return materials[color]
    def linear(channel):
        value = channel / 255
        return value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4

    mat = bpy.data.materials.new('RGB %02X%02X%02X' % color)
    mat.diffuse_color = (*map(linear, color), 1.0)
    materials[color] = mat
    return mat


def mesh(name, vertices, faces, colors, layer=render):
    vertices = [(x * SX, y * SY, z) for x, y, z in vertices]
    data = bpy.data.meshes.new(name)
    data.from_pydata(vertices, [], faces)
    data.update()
    obj = bpy.data.objects.new(name, data)
    layer.objects.link(obj)
    if layer == collision:
        obj.display_type = 'WIRE'
        obj.hide_render = True
        return obj
    for color in dict.fromkeys(colors):
        data.materials.append(material(color))
    for polygon, color in zip(data.polygons, colors):
        polygon.material_index = data.materials.find(material(color).name)
        faces_for_preview.append(([Vector(vertices[i]) for i in polygon.vertices], polygon.normal.copy(), color))
    return obj


def prism(name, base, underside, top, colors, layer=render):
    count = len(base)
    vertices = [(x, y, underside) for x, y in base] + [(x, y, top) for x, y in base]
    faces = [tuple(reversed(range(count))), tuple(range(count, 2 * count))]
    faces += [(i, (i+1) % count, (i+1) % count + count, i + count) for i in range(count)]
    return mesh(name, vertices, faces, [colors[i % len(colors)] for i in range(len(faces))], layer)


def block(name, x, y, sx, sy, z0, z1, colors, layer=render):
    base = [(x-sx/2, y-sy/2), (x+sx/2, y-sy/2), (x+sx/2, y+sy/2), (x-sx/2, y+sy/2)]
    return prism(name, base, z0, z1, colors, layer)


def rock(name, x, y, rx, ry, height, colors):
    count = RNG.choice((5, 6, 7))
    ring = [(math.cos(i*math.tau/count), math.sin(i*math.tau/count)) for i in range(count)]
    vertices = [(x + dx*rx, y + dy*ry, -0.17) for dx, dy in ring]
    vertices += [(x + rx*(dx*RNG.uniform(.48, .85) + .08),
                  y + ry*(dy*RNG.uniform(.51, .87) - .12), height*RNG.uniform(.72, 1.14)) for dx, dy in ring]
    vertices.append((x + rx*.13, y - ry*.11, height*1.18))
    faces = []
    for i in range(count):
        j = (i+1) % count
        faces.extend(((i, j, j+count), (i, j+count, i+count), (i+count, j+count, count*2)))
    mesh(name, vertices, faces, [RNG.choice(colors) for _ in faces])


def floor_grid(xs, ys, depth):
    vertices = [(x, y, -depth if abs(x) <= 16 and abs(y) <= 8 else 0) for y in ys for x in xs]
    triangles = []
    for iy in range(len(ys) - 1):
        for ix in range(len(xs) - 1):
            v = iy * len(xs) + ix
            r = v + len(xs)
            triangles += [(v, v+1, r+1), (v, r+1, r)] if (ix+iy) % 2 else [(v, v+1, r), (v+1, r+1, r)]
    return vertices, triangles


if PROFILE.basin_depth:
    # A dry bed is exported with continuous ramps at the banks. Native water
    # volumes, shore triggers, swimming and water shaders are separate work.
    floor, triangles = floor_grid([-40, -24, -16, 16, 24, 40], [-37, -14, -8, 8, 14, 44],
                                  PROFILE.basin_depth)
    mesh('COL · Leito', floor, triangles, STONE, collision)
else:
    floor, triangles = floor_grid([-40, -32, -24, -16, -8, 0, 8, 16, 24, 32, 40],
                                  [-37, -28, -19, -10, -1, 8, 17, 26, 35, 44], 0)
    platform = block('COL · Piso contínuo', 0, 3.5, 80, 81, -.4, 0, STONE, collision)
    if OPTIONS.colossus == 'gaius':
        platform['collision_surface'] = 'gaius_floor'
mesh('Piso — areia vulcânica', floor, triangles, [RNG.choice(SAND) for _ in triangles])

if OPTIONS.colossus == 'gaius':
    # An original raised disk, assigned the same impact surface class the
    # native sword script looks for. The radius leaves room to dodge across it.
    sectors = 16
    radius = 5.2
    disk = [(0.0, 0.0, .22)] + [
        (radius * math.cos(i * math.tau / sectors) / SX,
         radius * math.sin(i * math.tau / sectors) / SY, .22)
        for i in range(sectors)
    ]
    faces = [(0, i + 1, (i + 1) % sectors + 1) for i in range(sectors)]
    mesh('Piso · Disco de impacto', disk, faces,
         [(198, 204, 200) if i % 2 else (190, 197, 192) for i in range(sectors)])
    plate = mesh('COL · Disco de impacto', disk, faces, STONE, collision)
    plate['collision_surface'] = 'gaius_impact_plate'

# Duas entradas deslocadas, uma ao sul e outra ao norte. As paredes e as
# barreiras externas possuem volumes de colisão com as mesmas dimensões.
walls = [(-22.5, -26, 19, 2.5), (13.5, -26, 37, 2.5), (-4, 28, 56, 2.5),
         (31, 28, 2, 2.5), (-32, 1, 2.5, 54), (32, 1, 2.5, 54),
         (-13, -31.5, 2.5, 11), (-5, -31.5, 2.5, 11), (-9, -36, 10, 2.5),
         (24, 34, 2.5, 12), (30, 34, 2.5, 12), (27, 40, 8.5, 2.5)]
for i, (x, y, sx, sy) in enumerate(walls):
    h = 2.0 + .47 * (i % 5) + PROFILE.wall_rise
    block(f'Muralha {i+1:02d} · embasamento', x, y, sx, sy, 0, h, STONE)
    block(f'COL · Muralha {i+1:02d}', x, y, sx, sy, 0, h+.35, STONE, collision)
    long_x = sx > sy
    length = max(sx, sy)
    count = max(1, round(length/3.5))
    for j in range(count):
        offset = (j + .5) * length/count - length/2
        block(f'Muralha {i+1:02d} · remate {j+1:02d}', x+offset if long_x else x,
              y if long_x else y+offset, length/count-.12 if long_x else sx,
              sy if long_x else length/count-.12, h-.02, h+.35, [STONE[j % 4], PALE])

# Paisagem externa de basalto em degraus. Os volumes ficam atrás das paredes.
for i in range(36):
    angle = i*math.tau/36
    x, y = 40*math.cos(angle), 38*math.sin(angle) + 4
    if ((y < -25 and -14 < x < -4) or (y > 25 and 23 < x < 31)):
        continue
    rx, ry = RNG.uniform(2.7, 6), RNG.uniform(2.7, 5)
    limit_x = 34.5 if x > 0 else -34.5
    limit_y = 31.2 if y > 4 else -29.2
    # Preserve a faixa de combate através do eixo dominante da elipse.
    if abs(math.cos(angle)) > .72:
        x = max(x, limit_x + rx) if x > 0 else min(x, limit_x - rx)
    else:
        y = max(y, limit_y + ry) if y > 4 else min(y, limit_y - ry)
    height = RNG.uniform(2.5, 10) * (1 if y > 0 else .55)
    rock(f'Basalto externo {i+1:02d}', x, y, rx, ry, height, STONE)

if BASELINE:
    for i, (x, y) in enumerate([(-29, 19), (-28, 16), (28, -14), (29, -16), (-25, 23), (26, -18)]):
        rx, ry, h = RNG.uniform(.8, 2.2), RNG.uniform(.8, 1.5), RNG.uniform(.7, 1.9)
        rock(f'Marco mineral {i+1:02d}', x, y, rx, ry, h, STONE)
        block(f'COL · Marco {i+1:02d}', x, y, rx*1.3, ry*1.3, 0, h*.76, STONE, collision)


def add_feature(feature):
    x, y, w, length, height = feature.x, feature.y, feature.width, feature.length, feature.height
    for name, layer in ((feature.name, render), ('COL · ' + feature.name, collision)):
        if feature.ramp:
            x0, x1 = x - w / 2, x + w / 2
            y0, y1 = y - length / 2, y + length / 2
            vertices = [(x0, y0, 0), (x1, y0, 0), (x1, y1, 0), (x0, y1, 0),
                        (x1, y1, height), (x0, y1, height)]
            faces = [(3, 2, 1, 0), (0, 1, 4, 5), (1, 2, 4), (2, 3, 5, 4), (3, 0, 5)]
            mesh(name, vertices, faces, [STONE[0], SAND[1], STONE[1], STONE[3], STONE[2]], layer)
        else:
            block(name, x, y, w, length, -.25, height, [STONE[0], SAND[1], STONE[2]], layer)


for feature in PROFILE.features:
    add_feature(feature)

# Bandeirolas e mastros distinguem as duas entradas.
for side, (x, y, h) in enumerate([(-15, -27.5, 6), (-3, -27.5, 5), (22, 27, 6.4), (31, 26.9, 4.8)]):
    h += PROFILE.wall_rise
    block(f'Mastro {side+1}', x, y, .23, .23, 0, h, [STONE[3], PALE])
    mesh(f'Bandeirola {side+1}', [(x, y, h), (x+2.05, y+.29, h-.13), (x+1.67, y+.61, h-1.25),
                                  (x+.72, y+.06, h-.94), (x, y, h-1.26)],
         [(0, 1, 3), (1, 2, 3), (0, 3, 4)], [RUST, (119, 51, 49), PALE])


def marker(name, position, kind, size, yaw=0):
    obj = bpy.data.objects.new(name, None)
    spawns.objects.link(obj)
    obj.empty_display_type = kind
    obj.empty_display_size = size
    x, y, z = position
    obj.location = (x * SX, y * SY, z)
    obj.rotation_euler.z = math.radians(yaw)
    obj.show_name = True
    return obj


marker('spawn_player', (*PROFILE.player, 0), 'ARROWS', 1.7)
marker('spawn_colossus', (*PROFILE.colossus, 0), 'ARROWS', 3.1, 180)
marker('camera_intro', (16, -25, 8), 'ARROWS', 1.7)
marker('camera_target', (2, 4, 4.8), 'SPHERE', 1.1)
marker('limits_min', (-30, -24, 0), 'CUBE', 1.0)
marker('limits_max', (30, 26, 18), 'CUBE', 1.0)

camera_data = bpy.data.cameras.new('Câmera da prévia')
camera_data.type = 'ORTHO'
camera_data.ortho_scale = CAMERA_SCALE
camera = bpy.data.objects.new('Câmera da prévia', camera_data)
render.objects.link(camera)
camera.location = CAMERA_POS
camera.rotation_euler = (Vector(CAMERA_TARGET)-camera.location).to_track_quat('-Z', 'Y').to_euler()
scene.camera = camera
collision.hide_viewport = True
for screen in bpy.data.screens:
    for area in screen.areas:
        if area.type == 'VIEW_3D':
            area.spaces.active.shading.color_type = 'MATERIAL'
            area.spaces.active.region_3d.view_perspective = 'CAMERA'
            area.spaces.active.region_3d.view_camera_zoom = 11
            area.spaces.active.overlay.show_extras = False


def preview(path):
    """Rasteriza os triângulos do .blend com luz plana e Z-buffer em CPU."""
    width, height = SCREEN
    camera_origin = Vector(CAMERA_POS)
    forward = (Vector(CAMERA_TARGET)-camera_origin).normalized()
    right = forward.cross(Vector((0., 0., 1.))).normalized()
    up = right.cross(forward)
    scale = width / CAMERA_SCALE
    data = bytearray(width*height*3)
    deepest = [math.inf] * (width*height)
    for y in range(height):
        t = round(y/height*26)/26
        for x in range(width):
            pos = (y*width+x)*3
            sky = tuple(round(a+(b-a)*t) for a, b in zip(SKY_TOP, SKY_BOTTOM))
            if (x-279)**2 + (y-48)**2 <= 12**2:
                sky = (245, 199, 148)
            data[pos:pos+3] = bytes(sky)

    def project(vertex):
        delta = vertex-camera_origin
        return (width*.5 + delta.dot(right)*scale,
                height*.5 - delta.dot(up)*scale, delta.dot(forward))

    def edge(a, b, x, y):
        return (x-a[0])*(b[1]-a[1]) - (y-a[1])*(b[0]-a[0])

    sun = Vector((-.47, -.69, .76)).normalized()
    for vertices, normal, color in faces_for_preview:
        points = [project(v) for v in vertices]
        fog = min(.36, max(0., (sum(p[2] for p in points)/len(points)-75)/115))
        light = .64 + .41*max(0., normal.dot(sun))
        tone = bytes(max(0, min(255, round(c*light*(1-fog)+f*fog))) for c, f in zip(color, SKY_BOTTOM))
        a = points[0]
        for b, c in zip(points[1:], points[2:]):
            area = edge(a, b, c[0], c[1])
            if abs(area) < .0001:
                continue
            for y in range(max(0, math.floor(min(a[1], b[1], c[1]))), min(height, math.ceil(max(a[1], b[1], c[1])))):
                for x in range(max(0, math.floor(min(a[0], b[0], c[0]))), min(width, math.ceil(max(a[0], b[0], c[0])))):
                    wa = edge(b, c, x+.5, y+.5) / area
                    wb = edge(c, a, x+.5, y+.5) / area
                    wc = 1 - wa - wb
                    if min(wa, wb, wc) < -1e-6:
                        continue
                    depth = wa*a[2] + wb*b[2] + wc*c[2]
                    i = y*width+x
                    if depth < deepest[i]:
                        deepest[i] = depth
                        data[i*3:i*3+3] = tone
    scale_up = 3
    rows = []
    for y in range(height):
        pixels = [data[(y*width+x)*3:(y*width+x+1)*3] * scale_up for x in range(width)]
        rows.extend([b'\0' + b''.join(pixels)]*scale_up)

    def chunk(name, payload):
        return struct.pack('!I', len(payload)) + name + payload + struct.pack('!I', zlib.crc32(name+payload))

    header = struct.pack('!IIBBBBB', width*scale_up, height*scale_up, 8, 2, 0, 0, 0)
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'IDAT', zlib.compress(b''.join(rows))) + chunk(b'IEND', b''))


def validate_layout():
    # Validação geométrica dos volumes exportáveis, independente da vista.
    vertices, polygons = [], []
    for obj in collision.objects:
        offset = len(vertices)
        vertices.extend(vertex.co for vertex in obj.data.vertices)
        polygons.extend(tuple(offset + i for i in polygon.vertices) for polygon in obj.data.polygons)
    geometry = BVHTree.FromPolygons(vertices, polygons)
    def surface(x, y):
        hit, normal, _, _ = geometry.ray_cast(Vector((x, y, 14)), Vector((0, 0, -1)), 30)
        assert hit is not None, (x, y)
        return hit.z, normal.z

    positions = [bpy.data.objects[name].location for name in ('spawn_player', 'spawn_colossus')]
    positions += [Vector((x * SX, y * SY, 0)) for x, y in ((-9, -31), (-9, -26), (27, 28), (27, 35))]
    for position in positions:
        for offset_x, offset_y in ((0, 0), (-.9, 0), (.9, 0), (0, -.9), (0, .9)):
            x, y = position.x + offset_x, position.y + offset_y
            height, normal = surface(x, y)
            assert abs(height) < 1e-4 and normal > .99, (x, y, height, normal)
    for feature in PROFILE.features:
        height, normal = surface(feature.x * SX, feature.y * SY)
        expected = feature.height / 2 if feature.ramp else feature.height
        assert abs(height - expected) < 1e-4 and normal > .9, (feature.name, height, normal)
    if PROFILE.basin_depth:
        height, normal = surface(0, 0)
        assert abs(height + PROFILE.basin_depth) < 1e-4 and normal > .99, (height, normal)
    for x, y, direction, distance_to_end in ((-9, -16, -1, 18.75), (27, 18, 1, 20.75)):
        for lateral_offset in (-.9, 0, .9):
            for z in (.25, 1.7):
                start = Vector((x * SX + lateral_offset, y * SY, z))
                _, _, _, distance = geometry.ray_cast(start, Vector((0, direction, 0)), 25 * SY)
                assert distance is not None and abs(distance - distance_to_end * SY) < 1e-4, (x, y, direction, distance)
    # Test the side boundary behind the southern approach. Each variant can
    # place cover or ramps along the central cross-section.
    lateral_y = 0 if BASELINE else -23 * SY
    for direction in (-1, 1):
        _, _, _, distance = geometry.ray_cast(Vector((0, lateral_y, 1)), Vector((direction, 0, 0)), 35 * SX)
        assert distance is not None and abs(distance - 30.75 * SX) < 1e-4, (direction, distance)
    assert len(spawns.objects) == 6
    print('Validação geométrica: piso, spawns, acessos e contenção lateral aprovados.')


validate_layout()
OUT.mkdir(parents=True, exist_ok=True)
bpy.context.preferences.filepaths.save_version = 0
bpy.ops.wm.save_as_mainfile(filepath=str(OUT.resolve() / f'{STEM}.blend'), compress=True)
if OPTIONS.export:
    from exportar_arena import main as export

    export()
if not OPTIONS.no_preview:
    preview(OUT / f'{STEM}.png')
print('Arena:', len(render.objects), 'objetos de apresentação,', len(collision.objects),
      'volumes de colisão e', len(spawns.objects), 'marcadores')
