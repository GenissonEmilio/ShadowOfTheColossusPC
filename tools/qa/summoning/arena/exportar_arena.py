"""Exporta a geometria e os marcadores da Bacia do Basalto em JSON.

Execute no diretório da arena com o Blender em segundo plano:
    blender -b bacia-do-basalto.blend -t 2 --python-exit-code 1 --python exportar_arena.py

As coordenadas são (X, Z, -Y) do Blender, em metros e com Y para cima.
As matrizes dos marcadores têm quatro linhas e multiplicam vetores-coluna.
Para limites, calcule o mínimo e o máximo por eixo entre os dois marcadores.
"""

import json
from pathlib import Path

import bpy
from mathutils import Matrix


AXES = Matrix(((1, 0, 0, 0), (0, 0, 1, 0), (0, -1, 0, 0), (0, 0, 0, 1)))
INVERSE_AXES = AXES.transposed()


def export_meshes(collection, depsgraph, include_materials=False):
    meshes = []
    for obj in sorted(collection.all_objects, key=lambda item: item.name):
        if obj.type != 'MESH':
            continue
        evaluated = obj.evaluated_get(depsgraph)
        world = AXES @ evaluated.matrix_world
        mesh = evaluated.to_mesh()
        try:
            mesh.calc_loop_triangles()
            mirrored = world.to_3x3().determinant() < 0
            triangles = [tuple(reversed(face.vertices)) if mirrored else tuple(face.vertices)
                         for face in mesh.loop_triangles]
            if not triangles:
                raise ValueError(f'Malha sem triângulos em {collection.name}: {obj.name}')

            exported = {
                'name': obj.name,
                'vertices': [tuple(world @ vertex.co) for vertex in mesh.vertices],
                'triangles': triangles,
            }
            if obj.get('collision_surface'):
                exported['surface'] = obj['collision_surface']
            if include_materials:
                exported['materials_rgba_linear'] = [tuple(mat.diffuse_color) if mat else None
                                                     for mat in mesh.materials]
                exported['triangle_materials'] = [face.material_index for face in mesh.loop_triangles]
            meshes.append(exported)
        finally:
            evaluated.to_mesh_clear()
    return meshes


def export_markers(collection, depsgraph):
    markers = []
    for obj in sorted(collection.all_objects, key=lambda item: item.name):
        if obj.type != 'EMPTY':
            continue
        world = obj.evaluated_get(depsgraph).matrix_world
        transform = AXES @ world @ INVERSE_AXES
        markers.append({'name': obj.name, 'transform': [tuple(row) for row in transform]})
    return markers


def main():
    if not bpy.data.filepath:
        raise ValueError('Abra uma cena Bacia do Basalto salva antes de executar a exportação.')
    arena = Path(bpy.data.filepath).resolve()
    scene = bpy.context.scene
    if scene.unit_settings.system != 'METRIC' or scene.unit_settings.scale_length != 1.0:
        raise ValueError('A cena deve usar uma unidade Blender por metro.')

    render, collision, spawns = (scene.collection.children[name] for name in ('Render', 'Collision', 'Spawns'))
    # A coleção invisível no viewport precisa entrar no grafo de avaliação.
    collision.hide_viewport = False
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()

    render_meshes = export_meshes(render, depsgraph, include_materials=True)
    collision_meshes = export_meshes(collision, depsgraph)
    markers = export_markers(spawns, depsgraph)
    if not all((render_meshes, collision_meshes, markers)):
        raise ValueError('Cada coleção deve fornecer ao menos um elemento exportável.')

    streams = {
        'render': {'meshes': render_meshes},
        'collision': {'meshes': collision_meshes},
        'spawns': {'markers': markers},
    }
    files = {}
    for suffix, stream in streams.items():
        path = arena.with_suffix(f'.{suffix}.json')
        payload = {'version': 1, 'source': arena.name, 'unit': 'm', 'axes_from_blender': ['X', 'Z', '-Y'], **stream}
        if scene.get('colossus') and scene['colossus'] != 'gaius':
            payload['profile'] = {
                'colossus': scene['colossus'],
                'boss_id': scene['colossus_id'],
                'native_mechanics': scene['native_mechanics'],
            }
        files[path] = json.dumps(payload, ensure_ascii=False, allow_nan=False, separators=(',', ':')) + '\n'
    for path, data in files.items():
        path.write_text(data, encoding='utf-8')
        print(path)


if __name__ == '__main__':
    main()
