# SPDX-License-Identifier: GPL-3.0-or-later
import bpy
import numpy as np
from mathutils import Vector


def shader(mat):
    if mat.node_tree:
        for node in mat.node_tree.nodes:
            if node.type == 'OUTPUT_MATERIAL' and node.is_active_output:
                for link in node.inputs['Surface'].links:
                    if link.from_node.type == 'BSDF_PRINCIPLED':
                        return node, link.from_node
    raise ValueError("需要直接连接输出的 Principled BSDF")


def unwrap(ctx, obj, size):
    layers = obj.data.uv_layers
    prev = layers.active_index
    render = next((u.name for u in layers if u.active_render), None)
    layer = layers.new(name="7X_Bake", do_init=False)
    if not layer:
        raise ValueError("UV 图层已满")
    name = layer.name
    layers.active_index = len(layers)-1
    layer.active_render = True
    for ob in ctx.selected_objects:
        ob.select_set(False)
    obj.select_set(True)
    ctx.view_layer.objects.active = obj
    bpy.ops.object.mode_set(mode='EDIT')
    try:
        bpy.ops.mesh.reveal()
        bpy.ops.mesh.select_all(action='SELECT')
        if 'FINISHED' not in bpy.ops.uv.smart_project(angle_limit=1.05, island_margin=.002):
            raise ValueError("展 UV 失败")
        bpy.ops.uv.select_all(action='SELECT')
        bpy.ops.uv.minimize_stretch(iterations=12)
        bpy.ops.uv.pack_islands(rotate=True, margin_method='ADD', margin=5/size)
    finally:
        bpy.ops.object.mode_set(mode='OBJECT')
    return name, render, prev


def bake_maps(ctx, src, low, size):
    scene = ctx.scene
    engine, samples = scene.render.engine, scene.cycles.samples
    original = low.data
    high = None
    temps, mats, images = [], [], []
    success = False
    try:
        if any(s.link == 'OBJECT' for s in low.material_slots):
            raise ValueError("不支持对象级材质覆盖")
        low.data = original.copy()
        high = src.copy()
        high.data = src.data.copy()
        ctx.scene.collection.objects.link(high)
        high.hide_render = False
        if not high.material_slots:
            default = bpy.data.materials.new("Default")
            temps.append(default)
            default.use_nodes = True
            high.data.materials.append(default)
            low.data.materials.append(default)
        targets = []
        for i, slot in enumerate(high.material_slots):
            mat = slot.material
            if not mat:
                raise ValueError("存在空材质槽")
            shader(mat)
            h, l = mat.copy(), mat.copy()
            temps.append(h)
            mats.append(l)
            high.data.materials[i] = h
            low.data.materials[i] = l
            tree = l.node_tree
            uv = tree.nodes.new('ShaderNodeUVMap')
            uv.location = (-1450, -700)
            targets.append((tree, uv, shader(l)[1]))
        ctx.view_layer.update()
        name, render, prev = unwrap(ctx, low, size)
        high.select_set(True)
        scene.render.engine = 'CYCLES'
        scene.cycles.samples = 1
        dist = max((Vector(high.bound_box[6])-Vector(high.bound_box[0])).length*.025, 1e-6)
        for kind in ('NORMAL', 'EMIT'):
            normal = kind == 'NORMAL'
            if not normal:
                for slot in high.material_slots:
                    mat = slot.material
                    output, bsdf = shader(mat)
                    tree = mat.node_tree
                    emit = tree.nodes.new('ShaderNodeEmission')
                    color = bsdf.inputs['Base Color']
                    if color.is_linked:
                        tree.links.new(color.links[0].from_socket, emit.inputs[0])
                    else:
                        emit.inputs[0].default_value = color.default_value
                    tree.links.new(emit.outputs[0], output.inputs['Surface'])
            img = bpy.data.images.new(low.name+('_Normal' if normal else '_BaseColor'),
                                      width=size, height=size, alpha=True, is_data=normal)
            images.append(img)
            nodes = []
            for tree, uv, bsdf in targets:
                uv.uv_map = name
                tex = tree.nodes.new('ShaderNodeTexImage')
                tex.image = img
                tex.location = (-1150, -1000 if normal else -650)
                tree.links.new(uv.outputs[0], tex.inputs[0])
                tree.nodes.active = tex
                nodes.append(tex)
            result = bpy.ops.object.bake(type=kind, use_selected_to_active=True,
                      cage_extrusion=dist, max_ray_distance=dist*3, use_cage=False,
                      use_clear=True, margin=4, margin_type='EXTEND', uv_layer=name,
                      target='IMAGE_TEXTURES', save_mode='INTERNAL', normal_space='TANGENT')
            if 'FINISHED' not in result:
                raise ValueError("Cycles 未完成")
            pixels = np.empty(size*size*4, np.float32)
            img.pixels.foreach_get(pixels)
            if not pixels[3::4].any():
                raise ValueError("未命中原模型")
            img.pack()
            for (tree, uv, bsdf), tex in zip(targets, nodes):
                if normal:
                    node = tree.nodes.new('ShaderNodeNormalMap')
                    node.uv_map = name
                    node.location = (-800, -1000)
                    tree.links.new(tex.outputs[0], node.inputs['Color'])
                    tree.links.new(node.outputs[0], bsdf.inputs['Normal'])
                else:
                    tree.links.new(tex.outputs[0], bsdf.inputs['Base Color'])
        if render:
            low.data.uv_layers[render].active_render = True
            low.data.uv_layers.active_index = prev
        success = True
    finally:
        scene.cycles.samples = samples
        scene.render.engine = engine
        if high:
            mesh = high.data
            bpy.data.objects.remove(high, do_unlink=True)
            if not mesh.users:
                bpy.data.meshes.remove(mesh)
        if success:
            bpy.data.meshes.remove(original)
            low.data.name = low.name
        else:
            failed = low.data
            low.data = original
            if not failed.users:
                bpy.data.meshes.remove(failed)
        for mat in temps + ([] if success else mats):
            if not mat.users:
                bpy.data.materials.remove(mat)
        if not success:
            for img in images:
                if not img.users:
                    bpy.data.images.remove(img)
