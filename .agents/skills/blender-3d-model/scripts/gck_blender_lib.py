"""
Reusable Blender (bpy) Asset Toolkit for GameCreationKit.

Imported by procedural generators and adaptation scripts executed inside Blender
via `blender_runner.py` (which adds this folder to PYTHONPATH).

Coordinate Convention:
  - Author inside Blender with: +X right, +Y forward, +Z up, 1 unit = 1 meter.
  - `export_gck_glb()` exports with `export_yup=True`, mapping directly to
    GameCreationKit right-handed coordinates: +X right, +Y up, -Z forward.

Compatible with Blender 3.6, 4.x, and 5.x APIs.
"""

from __future__ import annotations

import math
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple

import bpy
from mathutils import Euler, Matrix, Vector


# ==============================================================================
# Project Path & Scene Helpers
# ==============================================================================

def find_repo_root(start: Optional[Path] = None) -> Path:
    cur = (start or Path(__file__)).resolve()
    for p in [cur, *cur.parents]:
        if (p / "assets").is_dir() and (p / "src" / "engine").is_dir():
            return p
    return Path.cwd()


def reset_scene() -> None:
    """Clears default objects and orphaned datablocks for a clean deterministic build."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.unit_settings.system = "METRIC"
    scene.unit_settings.scale_length = 1.0


def ensure_collection(name: str) -> bpy.types.Collection:
    if name in bpy.data.collections:
        return bpy.data.collections[name]
    col = bpy.data.collections.new(name)
    bpy.context.scene.collection.children.link(col)
    return col


def select_only(objs: Sequence[bpy.types.Object], active: Optional[bpy.types.Object] = None) -> None:
    bpy.ops.object.select_all(action="DESELECT")
    for obj in objs:
        if obj and obj.name in bpy.data.objects:
            obj.select_set(True)
    target = active or (objs[0] if objs else None)
    if target is not None:
        bpy.context.view_layer.objects.active = target


def apply_transforms(objs: Sequence[bpy.types.Object], location: bool = False, rotation: bool = True, scale: bool = True) -> None:
    mesh_objs = [o for o in objs if o and o.type == "MESH"]
    if not mesh_objs:
        return
    select_only(mesh_objs)
    bpy.ops.object.transform_apply(location=location, rotation=rotation, scale=scale)


# ==============================================================================
# Mesh Shading, Modifiers, UVs & Normalization
# ==============================================================================

def set_smooth_by_angle(obj: bpy.types.Object, angle_deg: float = 35.0) -> None:
    """Blender 3.6 / 4.x / 5.x safe smooth-by-angle shading."""
    if obj.type != "MESH":
        return
    mesh = obj.data
    angle_rad = math.radians(angle_deg)
    # Mark all polygons smooth first
    if hasattr(mesh, "polygons"):
        mesh.polygons.foreach_set("use_smooth", [True] * len(mesh.polygons))

    # Blender 3.x: mesh.use_auto_smooth; Blender 4.1+: Edge Split / Weighted Normal or sharp edges by angle
    if hasattr(mesh, "use_auto_smooth"):
        mesh.use_auto_smooth = True
        mesh.auto_smooth_angle = angle_rad
    else:
        select_only([obj])
        try:
            bpy.ops.object.shade_auto_smooth(angle=angle_rad)
        except Exception:
            # Fallback: mark sharp edges directly in bmesh
            import bmesh
            bm = bmesh.new()
            bm.from_mesh(mesh)
            bm.edges.ensure_lookup_table()
            for e in bm.edges:
                if len(e.link_faces) == 2:
                    ang = e.calc_face_angle(0.0)
                    e.smooth = ang <= angle_rad
                else:
                    e.smooth = False
            bm.to_mesh(mesh)
            bm.free()
    mesh.update()


def add_bevel(obj: bpy.types.Object, width: float = 0.012, segments: int = 2, angle_deg: float = 32.0, apply: bool = True) -> None:
    if obj.type != "MESH":
        return
    mod = obj.modifiers.new(name="GCK_Bevel", type="BEVEL")
    mod.width = width
    mod.segments = segments
    mod.limit_method = "ANGLE"
    mod.angle_limit = math.radians(angle_deg)
    mod.harden_normals = False
    if apply:
        select_only([obj])
        bpy.ops.object.modifier_apply(modifier=mod.name)


def boolean_op(target: bpy.types.Object, cutter: bpy.types.Object, operation: str = "DIFFERENCE", delete_cutter: bool = True) -> None:
    mod = target.modifiers.new(name=f"GCK_Bool_{operation}", type="BOOLEAN")
    mod.operation = operation
    mod.object = cutter
    if hasattr(mod, "solver"):
        mod.solver = "EXACT"
    select_only([target])
    bpy.ops.object.modifier_apply(modifier=mod.name)
    if delete_cutter:
        bpy.data.objects.remove(cutter, do_unlink=True)


def smart_uv_unwrap(objs: Sequence[bpy.types.Object], angle_deg: float = 66.0, island_margin: float = 0.02, uv_scale: float = 1.0) -> None:
    mesh_objs = [o for o in objs if o and o.type == "MESH"]
    for obj in mesh_objs:
        mesh = obj.data
        if not mesh.uv_layers:
            mesh.uv_layers.new(name="UVMap")
        select_only([obj])
        bpy.ops.object.mode_set(mode="EDIT")
        bpy.ops.mesh.select_all(action="SELECT")
        bpy.ops.uv.smart_project(
            angle_limit=math.radians(angle_deg),
            island_margin=island_margin,
            correct_aspect=True,
        )
        bpy.ops.object.mode_set(mode="OBJECT")
        if abs(uv_scale - 1.0) > 1e-5 and mesh.uv_layers.active:
            for loop in mesh.uv_layers.active.data:
                loop.uv.x *= uv_scale
                loop.uv.y *= uv_scale


def recalculate_normals(objs: Sequence[bpy.types.Object]) -> None:
    for obj in objs:
        if not obj or obj.type != "MESH":
            continue
        select_only([obj])
        bpy.ops.object.mode_set(mode="EDIT")
        bpy.ops.mesh.select_all(action="SELECT")
        bpy.ops.mesh.normals_make_consistent(inside=False)
        bpy.ops.object.mode_set(mode="OBJECT")


def compute_world_bounds(objs: Sequence[bpy.types.Object]) -> Tuple[Vector, Vector]:
    mins = Vector((1e18, 1e18, 1e18))
    maxs = Vector((-1e18, -1e18, -1e18))
    found = False
    for obj in objs:
        if not obj or obj.type != "MESH":
            continue
        for corner in obj.bound_box:
            w = obj.matrix_world @ Vector(corner)
            mins.x = min(mins.x, w.x)
            mins.y = min(mins.y, w.y)
            mins.z = min(mins.z, w.z)
            maxs.x = max(maxs.x, w.x)
            maxs.y = max(maxs.y, w.y)
            maxs.z = max(maxs.z, w.z)
            found = True
    if not found:
        return Vector((0, 0, 0)), Vector((0, 0, 0))
    return mins, maxs


def normalize_asset(
    objs: Sequence[bpy.types.Object],
    target_height: Optional[float] = None,
    target_max_dim: Optional[float] = None,
    ground_z: bool = True,
    center_xy: bool = True,
    rotate_z_deg: float = 0.0,
) -> Dict[str, List[float]]:
    """Normalizes scale, heading, and pivot (bottom-center at origin by default) and applies transforms."""
    mesh_objs = [o for o in objs if o and o.type == "MESH"]
    if not mesh_objs:
        return {"min": [0, 0, 0], "max": [0, 0, 0], "size": [0, 0, 0]}

    # Apply existing scale/rot before measuring
    apply_transforms(mesh_objs, location=False, rotation=True, scale=True)

    if abs(rotate_z_deg) > 1e-5:
        rot = Euler((0.0, 0.0, math.radians(rotate_z_deg)), "XYZ").to_matrix().to_4x4()
        for o in mesh_objs:
            o.matrix_world = rot @ o.matrix_world
        apply_transforms(mesh_objs, location=True, rotation=True, scale=True)

    bmin, bmax = compute_world_bounds(mesh_objs)
    size = bmax - bmin

    scale_factor = 1.0
    if target_height is not None and size.z > 1e-6:
        scale_factor = float(target_height) / float(size.z)
    elif target_max_dim is not None and max(size.x, size.y, size.z) > 1e-6:
        scale_factor = float(target_max_dim) / float(max(size.x, size.y, size.z))

    if abs(scale_factor - 1.0) > 1e-5:
        for o in mesh_objs:
            o.scale *= scale_factor
            o.location *= scale_factor
        apply_transforms(mesh_objs, location=False, rotation=False, scale=True)
        bmin, bmax = compute_world_bounds(mesh_objs)

    offset = Vector((0.0, 0.0, 0.0))
    if center_xy:
        offset.x = -0.5 * (bmin.x + bmax.x)
        offset.y = -0.5 * (bmin.y + bmax.y)
    if ground_z:
        offset.z = -bmin.z

    if offset.length > 1e-6:
        for o in mesh_objs:
            o.location += offset
        apply_transforms(mesh_objs, location=True, rotation=True, scale=True)

    bmin, bmax = compute_world_bounds(mesh_objs)
    size = bmax - bmin
    return {
        "min": [round(float(bmin.x), 4), round(float(bmin.y), 4), round(float(bmin.z), 4)],
        "max": [round(float(bmax.x), 4), round(float(bmax.y), 4), round(float(bmax.z), 4)],
        "size": [round(float(size.x), 4), round(float(size.y), 4), round(float(size.z), 4)],
    }


# ==============================================================================
# GameCreationKit PBR / ORM Material Builder
# ==============================================================================

def _srgb_to_linear(c: float) -> float:
    c = max(0.0, min(1.0, float(c)))
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def _ensure_gltf_settings_group() -> bpy.types.NodeTree:
    """Creates the standard `glTF Material Output` node group recognized by Blender's glTF exporter for AO."""
    name = "glTF Material Output"
    if name in bpy.data.node_groups:
        return bpy.data.node_groups[name]
    grp = bpy.data.node_groups.new(name, "ShaderNodeTree")
    if hasattr(grp, "interface"):
        # Blender 4.x+
        grp.interface.new_socket(name="Occlusion", in_out="INPUT", socket_type="NodeSocketFloat")
    else:
        grp.inputs.new("NodeSocketFloat", "Occlusion")
    return grp


def _load_image_cached(path: Path, colorspace: str) -> Optional[bpy.types.Image]:
    if not path.is_file():
        return None
    norm = str(path.resolve())
    for img in bpy.data.images:
        if img.filepath and str(Path(bpy.path.abspath(img.filepath)).resolve()) == norm:
            return img
    img = bpy.data.images.load(str(path))
    try:
        img.colorspace_settings.name = colorspace
    except Exception:
        pass
    return img


def create_gck_material(
    name: str,
    base_color_srgb: Tuple[float, float, float] = (0.8, 0.8, 0.8),
    metallic: float = 0.0,
    roughness: float = 0.65,
    texture_set: Optional[str] = None,
    normal_scale: float = 0.85,
    emissive: float = 0.0,
    repo_root: Optional[Path] = None,
) -> bpy.types.Material:
    """
    Creates a PBR material tailored for GameCreationKit's `Model3D.cpp` + `SceneRenderer3D`.

    texture_set options (auto-loaded from `assets/textures/`):
      - "Paint"     -> vehicles/Paint_{Albedo,Normal,ORM}.png
      - "Metal"     -> vehicles/Metal_{Albedo,Normal,ORM}.png
      - "Rubber"    -> vehicles/Rubber_{Albedo,Normal,ORM}.png
      - "SandDunes" -> terrain/SandDunes_{Albedo,Normal}.png
      - "SandRock"  -> terrain/SandRock_{Albedo,Normal}.png
      - None        -> solid PBR color (ideal for crisp cel-shaded details / glowing sights)
    """
    if name in bpy.data.materials:
        mat = bpy.data.materials[name]
    else:
        mat = bpy.data.materials.new(name=name)
    if bpy.app.version < (5, 0, 0):
        mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    out.location = (500, 0)

    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    bsdf.location = (180, 0)
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    lin_col = (_srgb_to_linear(base_color_srgb[0]), _srgb_to_linear(base_color_srgb[1]), _srgb_to_linear(base_color_srgb[2]), 1.0)
    bsdf.inputs["Base Color"].default_value = lin_col
    bsdf.inputs["Metallic"].default_value = float(metallic)
    bsdf.inputs["Roughness"].default_value = float(roughness)

    if emissive > 0.0:
        # Blender 4.x uses "Emission Color" + "Emission Strength"
        em_col_in = bsdf.inputs.get("Emission Color") or bsdf.inputs.get("Emission")
        if em_col_in is not None:
            em_col_in.default_value = lin_col
        em_str_in = bsdf.inputs.get("Emission Strength")
        if em_str_in is not None:
            em_str_in.default_value = float(emissive)

    if texture_set:
        root = repo_root or find_repo_root()
        tex_map = {
            "Paint": root / "assets" / "textures" / "vehicles" / "Paint",
            "Metal": root / "assets" / "textures" / "vehicles" / "Metal",
            "Rubber": root / "assets" / "textures" / "vehicles" / "Rubber",
            "SandDunes": root / "assets" / "textures" / "terrain" / "SandDunes",
            "SandRock": root / "assets" / "textures" / "terrain" / "SandRock",
        }
        prefix = tex_map.get(texture_set)
        if prefix is not None:
            alb_img = _load_image_cached(Path(f"{prefix}_Albedo.png"), "sRGB")
            nrm_img = _load_image_cached(Path(f"{prefix}_Normal.png"), "Non-Color")
            orm_img = _load_image_cached(Path(f"{prefix}_ORM.png"), "Non-Color")

            if alb_img is not None:
                tex_alb = nt.nodes.new("ShaderNodeTexImage")
                tex_alb.image = alb_img
                tex_alb.location = (-460, 260)
                # Multiply albedo texture by tint color so baseColorFactor matches Borderlands palette
                mix = nt.nodes.new("ShaderNodeMix")
                mix.data_type = "RGBA"
                mix.blend_type = "MULTIPLY"
                mix.inputs["Factor"].default_value = 1.0
                mix.inputs["B"].default_value = lin_col
                mix.location = (-120, 260)
                nt.links.new(tex_alb.outputs["Color"], mix.inputs["A"])
                nt.links.new(mix.outputs["Result"], bsdf.inputs["Base Color"])

            if orm_img is not None:
                tex_orm = nt.nodes.new("ShaderNodeTexImage")
                tex_orm.image = orm_img
                tex_orm.location = (-460, -40)

                sep = nt.nodes.new("ShaderNodeSeparateColor")
                sep.location = (-200, -40)
                nt.links.new(tex_orm.outputs["Color"], sep.inputs["Color"])

                # R=AO -> glTF Occlusion, G=Roughness, B=Metallic (exact GCK ORM packing)
                nt.links.new(sep.outputs["Green"], bsdf.inputs["Roughness"])
                nt.links.new(sep.outputs["Blue"], bsdf.inputs["Metallic"])

                gltf_out = nt.nodes.new("ShaderNodeGroup")
                gltf_out.node_tree = _ensure_gltf_settings_group()
                gltf_out.location = (180, -340)
                nt.links.new(sep.outputs["Red"], gltf_out.inputs["Occlusion"])

            if nrm_img is not None:
                tex_nrm = nt.nodes.new("ShaderNodeTexImage")
                tex_nrm.image = nrm_img
                tex_nrm.location = (-460, -340)

                nrm_map = nt.nodes.new("ShaderNodeNormalMap")
                nrm_map.location = (-160, -340)
                nrm_map.inputs["Strength"].default_value = float(normal_scale)
                nt.links.new(tex_nrm.outputs["Color"], nrm_map.inputs["Color"])
                nt.links.new(nrm_map.outputs["Normal"], bsdf.inputs["Normal"])

    return mat


def assign_material(obj: bpy.types.Object, mat: bpy.types.Material) -> None:
    if obj.type != "MESH":
        return
    if obj.data.materials:
        obj.data.materials[0] = mat
    else:
        obj.data.materials.append(mat)


# ==============================================================================
# Simple Rigid / Socket Rig Builder (Compatible with GCK ozz-animation)
# ==============================================================================

def build_rigid_rig(
    armature_name: str,
    bones: Sequence[Tuple[str, Optional[str], Tuple[float, float, float], Tuple[float, float, float]]],
    part_to_bone: Dict[bpy.types.Object, str],
) -> bpy.types.Object:
    """
    Creates an Armature with named bones/sockets and rigidly binds each mesh part
    (weight 1.0) to its assigned bone, ready for `Model3D::Load()` + `video-to-3d-anim`.

    bones: list of (name, parent_name_or_None, head_xyz, tail_xyz) in Blender coords.
    """
    arm_data = bpy.data.armatures.new(armature_name)
    arm_obj = bpy.data.objects.new(armature_name, arm_data)
    bpy.context.scene.collection.objects.link(arm_obj)

    select_only([arm_obj])
    bpy.ops.object.mode_set(mode="EDIT")
    created: Dict[str, bpy.types.EditBone] = {}
    for bname, pname, head, tail in bones:
        eb = arm_data.edit_bones.new(bname)
        eb.head = Vector(head)
        eb.tail = Vector(tail)
        if (eb.tail - eb.head).length < 1e-4:
            eb.tail = eb.head + Vector((0.0, 0.05, 0.0))
        if pname and pname in created:
            eb.parent = created[pname]
        created[bname] = eb
    bpy.ops.object.mode_set(mode="OBJECT")

    for part, bname in part_to_bone.items():
        if not part or part.type != "MESH":
            continue
        vg = part.vertex_groups.get(bname) or part.vertex_groups.new(name=bname)
        vg.add(list(range(len(part.data.vertices))), 1.0, "REPLACE")
        mod = part.modifiers.new(name="Armature", type="ARMATURE")
        mod.object = arm_obj
        part.parent = arm_obj

    return arm_obj


# ==============================================================================
# glTF 2.0 (.glb) Exporter Tuned for GameCreationKit
# ==============================================================================

def export_gck_glb(
    output_path: Path | str,
    selected_only: bool = False,
    export_animations: bool = True,
    export_tangents: bool = True,
    triangulate: bool = True,
) -> Path:
    """Exports scene (or selection) as a GameCreationKit-ready binary .glb."""
    out = Path(output_path).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)

    # Triangulate ngons so Blender computes exact glTF tangents with zero warnings
    temp_mods: List[Tuple[bpy.types.Object, str]] = []
    if triangulate:
        target_objs = (
            [o for o in bpy.context.selected_objects if o.type == "MESH"]
            if selected_only
            else [o for o in bpy.data.objects if o.type == "MESH"]
        )
        for obj in target_objs:
            if any(len(p.vertices) > 3 for p in obj.data.polygons):
                mod = obj.modifiers.new(name="_GCK_ExportTriangulate", type="TRIANGULATE")
                mod.keep_custom_normals = True
                temp_mods.append((obj, mod.name))

    # Filter kwargs against current Blender version's glTF operator properties
    op_props = set(bpy.ops.export_scene.gltf.get_rna_type().properties.keys())
    desired = {
        "filepath": str(out),
        "export_format": "GLB",
        "use_selection": selected_only,
        "export_yup": True,                  # Blender (+X,+Y fwd,+Z up) -> GCK (+X,+Y up,-Z fwd)
        "export_apply": True,                # Bake non-armature modifiers
        "export_texcoords": True,
        "export_normals": True,
        "export_tangents": export_tangents,
        "export_materials": "EXPORT",
        "export_image_format": "AUTO",
        "export_skins": True,
        "export_all_influences": False,      # Strict 4 influences per vertex (GCK SkinVertexWeights)
        "export_animations": export_animations,
        "export_lights": False,
        "export_cameras": False,
    }
    filtered = {k: v for k, v in desired.items() if k in op_props}
    try:
        bpy.ops.export_scene.gltf(**filtered)
    finally:
        for obj, mod_name in temp_mods:
            mod = obj.modifiers.get(mod_name)
            if mod is not None:
                obj.modifiers.remove(mod)
    return out
