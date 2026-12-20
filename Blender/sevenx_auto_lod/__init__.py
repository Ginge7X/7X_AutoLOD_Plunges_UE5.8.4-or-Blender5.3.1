# SPDX-License-Identifier: GPL-3.0-or-later
import os
import math
import traceback
import bpy
import numpy as np
from mathutils.bvhtree import BVHTree
from mathutils import Vector
from bpy.props import EnumProperty, IntProperty, StringProperty, PointerProperty
from bpy_extras.io_utils import ImportHelper
from .baking import bake_maps


def triangles(mesh):
    return len(mesh.loops) - 2 * len(mesh.polygons)


def allocate(counts, limit):
    if sum(counts) <= limit:
        return counts[:]
    if len(counts) > limit:
        raise ValueError("网格数量超过预算，每个网格至少需要一个三角面")
    # Water filling with a modest preference for small parts.
    weights = [n ** .82 for n in counts]
    lo, hi = 0., max(n/w for n, w in zip(counts, weights))
    for _ in range(48):
        mid = (lo + hi) / 2
        proposal = [min(n, max(1, int(mid*w))) for n, w in zip(counts, weights)]
        if sum(proposal) > limit:
            hi = mid
        else:
            lo = mid
    return [min(n, max(1, int(lo*w))) for n, w in zip(counts, weights)]


def uv_damage(mesh):
    """Area fraction with anisotropy >4 or collapsed UVs."""
    layer = next((u for u in mesh.uv_layers if u.active_render), None)
    if not layer:
        return 0.
    xyz = np.empty(len(mesh.vertices)*3, np.float32)
    uv = np.empty(len(mesh.loops)*2, np.float32)
    mesh.vertices.foreach_get("co", xyz)
    layer.uv.foreach_get("vector", uv)
    idx = np.empty(len(mesh.loop_triangles)*3, np.int32)
    mesh.loop_triangles.foreach_get("vertices", idx)
    a, b, c = xyz.reshape(-1, 3)[idx.reshape(-1, 3)].astype(float).transpose(1, 0, 2)
    mesh.loop_triangles.foreach_get("loops", idx)
    p, q, r = uv.reshape(-1, 2)[idx.reshape(-1, 3)].astype(float).transpose(1, 0, 2)
    x, y, u, v = b-a, c-a, q-p, r-p
    dot = lambda s, t: (s*t).sum(axis=1)
    area = np.linalg.norm(np.cross(x, y), axis=1)
    det = abs(u[:, 0]*v[:, 1] - u[:, 1]*v[:, 0])
    trace = dot(x,x)*dot(v,v) + dot(y,y)*dot(u,u) - 2*dot(x,y)*dot(u,v)
    bad = (trace > 4.25*area*det) | (det < 1e-15)
    return area[bad].sum() / max(area.sum(), 1e-30)


def surface_damage(src, low):
    # The target is bounded by the batch budget. Sample the source in local space.
    tree = BVHTree.FromPolygons([v.co.copy() for v in low.data.vertices],
                               [tuple(p.vertices) for p in low.data.polygons])
    diagonal = (Vector(src.bound_box[6]) - Vector(src.bound_box[0])).length
    threshold = max(1e-8, diagonal * .004)
    polys = src.data.polygons
    step = max(1, math.ceil(len(polys) / 2048))
    damaged = 0
    for i in range(0, len(polys), step):
        p = polys[i]
        _, normal, _, distance = tree.find_nearest(p.center)
        if distance is None or distance > threshold * 3:
            return True
        if distance > threshold or normal.dot(p.normal) < .86:
            damaged += 1
    return damaged > .015 * math.ceil(len(polys)/step)


def replace_mesh(obj, mesh):
    old = obj.data
    obj.data = mesh
    if not old.users:
        bpy.data.meshes.remove(old)


def evaluate(ctx, obj):
    deps = ctx.evaluated_depsgraph_get()
    result = bpy.data.meshes.new_from_object(obj.evaluated_get(deps),
                 preserve_all_data_layers=True, depsgraph=deps)
    obj.modifiers.clear()
    return result


def reduce_mesh(ctx, obj, budget):
    if triangles(obj.data) <= budget:
        return
    mod = obj.modifiers.new("Planar", 'DECIMATE')
    mod.decimate_type = 'DISSOLVE'
    mod.angle_limit = math.radians(.15)
    mod.delimit = {'UV', 'MATERIAL', 'SEAM', 'SHARP', 'NORMAL'}
    planar = evaluate(ctx, obj)
    if 0 < triangles(planar) < triangles(obj.data):
        replace_mesh(obj, planar)
    else:
        bpy.data.meshes.remove(planar)
    n = triangles(obj.data)
    if n <= budget:
        return
    ratio = budget / n
    for _ in range(6):
        mod = obj.modifiers.new("Collapse", 'DECIMATE')
        mod.ratio = ratio
        mod.use_collapse_triangulate = True
        result = evaluate(ctx, obj)
        count = triangles(result)
        if 0 < count <= budget:
            replace_mesh(obj, result)
            return
        bpy.data.meshes.remove(result)
        if not count:
            break
        ratio *= max(.1, (budget-1)/count)
    raise ValueError(f"{obj.name} 无法安全降至 {budget} 三角面，已保留原件")


def select_only(ctx, objects):
    for o in ctx.selected_objects:
        o.select_set(False)
    for o in objects:
        o.select_set(True)
    ctx.view_layer.objects.active = objects[0] if objects else None


def process(ctx, sources, settings):
    sources = [o for o in sources if o.type == 'MESH' and len(o.data.polygons)]
    if not sources:
        raise ValueError("没有找到带面的新网格")
    counts = [triangles(o.data) for o in sources]
    budgets = allocate(counts, settings.limit)
    if any(o.data.shape_keys or o.modifiers or o.library or not o.visible_get()
           for o in sources):
        raise ValueError("仅处理可见的静态网格，请先检查形态键、修改器、链接或隐藏状态")
    pairs = {}
    baked, warnings = 0, []
    states = [(o, o.hide_viewport, o.hide_render) for o in sources]
    try:
        for src, n, budget in zip(sources, counts, budgets):
            low = src.copy()
            pairs[src] = low
            low.data = src.data.copy()
            low.name = src.name + "_LOD"
            src.users_collection[0].objects.link(low)
            ctx.view_layer.update()
            reduce_mesh(ctx, low, budget)
            low.data.name = low.name
            low["7X_original"] = src
            low["7X_triangles"] = triangles(low.data)
            low["7X_bake"] = "OFF"
        # Complete all reductions before generating packed images.
        for src, n in zip(sources, counts):
            low = pairs[src]
            if triangles(low.data) >= n or settings.mode == 'OFF':
                continue
            if settings.mode == 'AUTO' and triangles(low.data)/n > .35 and (
                    not surface_damage(src, low) and
                    uv_damage(low.data) <= uv_damage(src.data) + .025 and
                    {p.material_index for p in src.data.polygons} ==
                    {p.material_index for p in low.data.polygons}):
                continue
            try:
                bake_maps(ctx, src, low, settings.size)
                baked += 1
                low["7X_bake"] = "OK"
            except Exception as exc:
                traceback.print_exc()
                low["7X_bake"] = str(exc)
                warnings.append(f"{src.name} 烘焙失败，沿用原材质与 UV ({exc})")
        for src, low in pairs.items():
            if src.parent in pairs:
                inv = low.matrix_parent_inverse.copy()
                low.parent = pairs[src.parent]
                low.matrix_parent_inverse = inv
        for src in sources:
            src.hide_viewport = src.hide_render = True
        ctx.view_layer.update()
        select_only(ctx, list(pairs.values()))
    except Exception:
        for src, hv, hr in states:
            src.hide_viewport, src.hide_render = hv, hr
        for low in pairs.values():
            data = low.data
            bpy.data.objects.remove(low, do_unlink=True)
            if not data.users:
                bpy.data.meshes.remove(data)
        raise
    total = sum(triangles(o.data) for o in pairs.values())
    settings.status = f"{len(pairs)} 个网格 · {sum(counts):,} → {total:,} 三角面 · 烘焙 {baked}"
    return warnings


class Settings(bpy.types.PropertyGroup):
    limit: IntProperty(name="总三角面上限", default=19999, min=1, max=19999)
    mode: EnumProperty(name="贴图烘焙", items=[
        ('AUTO', "自动", "减至原面数的 35% 以下、UV 明显拉伸或材质分区减少时尝试"),
        ('ALL', "全部减面网格", "为每个减面的网格投射基础色和法线"),
        ('OFF', "关闭", "沿用原材质和 UV")])
    size: IntProperty(name="贴图边长", default=1024, min=128, max=4096, subtype='PIXEL')
    status: StringProperty(options={'SKIP_SAVE'})


def run(op, ctx, objects):
    settings = ctx.scene.sevenx_lod
    try:
        warnings = process(ctx, objects, settings)
    except Exception as exc:
        traceback.print_exc()
        settings.status = str(exc)
        op.report({'WARNING'}, str(exc))
        return {'FINISHED'}
    for warning in warnings:
        op.report({'WARNING'}, warning)
    if warnings:
        settings.status += f" · 失败 {len(warnings)}"
    op.report({'INFO'}, settings.status)
    return {'FINISHED'}


class BudgetPreset(bpy.types.Operator):
    bl_idname = "sevenx.budget_preset"
    bl_label = "设置总三角面上限"
    bl_description = "只更新预算，不执行减面。可继续手动输入"
    value: IntProperty(min=1, max=19999)

    def execute(self, ctx):
        ctx.scene.sevenx_lod.limit = self.value
        return {'FINISHED'}


def draw_options(layout, ctx):
    st = ctx.scene.sevenx_lod
    layout.prop(st, "limit")
    row = layout.row(align=True)
    row.use_property_split = False
    for n in (19999, 10000, 5000):
        row.operator(BudgetPreset.bl_idname, text=f"{n:,}", depress=st.limit == n).value = n
    layout.prop(st, "mode")
    if st.mode != 'OFF':
        layout.prop(st, "size")


class ImportLOD(bpy.types.Operator, ImportHelper):
    bl_idname = "sevenx.import_lod"
    bl_label = "7X 导入并自动减面"
    bl_options = {'UNDO'}
    filename_ext = ""
    filter_glob: StringProperty(default="*.fbx;*.obj;*.gltf;*.glb;*.ply;*.stl;*.usd;*.usda;*.usdc;*.usdz",
                                options={'HIDDEN'})

    def draw(self, ctx):
        draw_options(self.layout, ctx)

    def execute(self, ctx):
        if ctx.mode != 'OBJECT':
            self.report({'ERROR'}, "请先切换至物体模式")
            return {'CANCELLED'}
        wm = bpy.ops.wm
        ext = os.path.splitext(self.filepath)[1].lower()
        importer = {'.fbx': wm.fbx_import, '.obj': wm.obj_import,
                    '.glb': bpy.ops.import_scene.gltf, '.gltf': bpy.ops.import_scene.gltf,
                    '.ply': wm.ply_import, '.stl': wm.stl_import,
                    **{e: wm.usd_import for e in ('.usd','.usda','.usdc','.usdz')}}.get(ext)
        if not importer:
            self.report({'ERROR'}, "不支持此文件格式")
            return {'CANCELLED'}
        before = {o.session_uid for o in bpy.data.objects}
        if 'FINISHED' not in importer(filepath=self.filepath):
            return {'CANCELLED'}
        ctx.view_layer.update()
        return run(self, ctx, [o for o in ctx.scene.objects if o.session_uid not in before])


class SelectedLOD(bpy.types.Operator):
    bl_idname = "sevenx.selected_lod"
    bl_label = "减面选中网格"
    bl_options = {'UNDO'}

    def execute(self, ctx):
        return run(self, ctx, ctx.selected_objects)


class RestoreLOD(bpy.types.Operator):
    bl_idname = "sevenx.restore_lod"
    bl_label = "切回选中低模的原件"
    bl_options = {'UNDO'}

    def execute(self, ctx):
        originals = []
        for low in ctx.selected_objects:
            src = low.get("7X_original") or low.get("MOTZIFY_original")
            if isinstance(src, bpy.types.Object) and src.name in ctx.view_layer.objects:
                src.hide_viewport = src.hide_render = False
                low.hide_viewport = low.hide_render = True
                originals.append(src)
        if originals:
            ctx.view_layer.update()
            select_only(ctx, originals)
        else:
            self.report({'WARNING'}, "请选中由插件生成的低模")
        return {'FINISHED'}


class LODPanel(bpy.types.Panel):
    bl_label = "自动减面 · Auto LOD"
    bl_idname = "VIEW3D_PT_sevenx_lod"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "7X"

    def draw(self, ctx):
        col = self.layout.column()
        col.enabled = ctx.mode == 'OBJECT'
        draw_options(col, ctx)
        col.operator(ImportLOD.bl_idname, icon='IMPORT')
        col.operator(SelectedLOD.bl_idname, icon='MOD_DECIM')
        col.operator(RestoreLOD.bl_idname, icon='LOOP_BACK')
        if ctx.scene.sevenx_lod.status:
            col.label(text=ctx.scene.sevenx_lod.status)


def menu(self, ctx):
    self.layout.operator(ImportLOD.bl_idname)


classes = (Settings, BudgetPreset, ImportLOD, SelectedLOD, RestoreLOD, LODPanel)


def register():
    for cls in classes:
        bpy.utils.register_class(cls)
    bpy.types.Scene.sevenx_lod = PointerProperty(type=Settings)
    bpy.types.TOPBAR_MT_file_import.append(menu)


def unregister():
    bpy.types.TOPBAR_MT_file_import.remove(menu)
    del bpy.types.Scene.sevenx_lod
    for cls in reversed(classes):
        bpy.utils.unregister_class(cls)
