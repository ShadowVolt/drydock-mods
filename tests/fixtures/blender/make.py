# SPDX-License-Identifier: MIT
# Makes the .glb fixtures of tests/convert-blender.test.mjs with Blender's own exporter, and writes down in expected.json what
# Blender itself says of them: where every corner stands, what color shows where, how every vertex moves. Nothing of the
# converter is used for the answers. The shapes are our own.
#
#   node tools/osm-sdk.mjs standard-body --out build/standard-body.glb
#   blender --background --factory-startup --python tests/fixtures/blender/make.py -- build/standard-body.glb
import json
import math
import os
import sys

import bpy
from mathutils import Matrix, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
BODY = os.path.abspath(sys.argv[sys.argv.index("--") + 1])
FPS = 24
answers = {"blender": bpy.app.version_string, "units": "meters, Blender's axes: X right, Y away, Z up"}


def clear():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.context.scene.render.fps = FPS


def export(name, **options):
    bpy.ops.export_scene.gltf(filepath=os.path.join(HERE, name + ".glb"), export_format="GLB", **options)


def new_object(name, verts, faces, parent=None):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    mesh.validate()
    obj = bpy.data.objects.new(name, mesh)
    obj.parent = parent
    bpy.context.collection.objects.link(obj)
    return obj


def box(name, lo, hi, parent=None):
    x0, y0, z0 = lo
    x1, y1, z1 = hi
    verts = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
    faces = [(0, 3, 2, 1), (4, 5, 6, 7), (0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7)]
    return new_object(name, verts, faces, parent)


def rounded(values):
    return [round(v, 5) for v in values]


def triangles():
    """Every triangle on show, in the world: its corners, and the way its front looks."""
    out = []
    graph = bpy.context.evaluated_depsgraph_get()
    for inst in graph.object_instances:
        if inst.object.type != "MESH":
            continue
        mesh = inst.object.to_mesh()
        mesh.calc_loop_triangles()
        place = inst.matrix_world.copy()
        turn = place.to_3x3().inverted().transposed()
        for tri in mesh.loop_triangles:
            out.append({
                "at": [rounded(place @ mesh.vertices[v].co) for v in tri.vertices],
                "front": rounded((turn @ tri.normal).normalized()),
            })
        inst.object.to_mesh_clear()
    return out


# ---- A model of several objects: moved, turned, stretched, one inside another, one mirrored, one with a modifier.
clear()
hull = box("hull", (-1, -2, 0), (1, 2, 0.5))
hull.location = (1, 2, 3)
hull.rotation_euler = (0.2, -0.3, 0.7)
hull.scale = (1, 1.5, 0.5)
fin = new_object("fin", [(0, 0, 0), (0.4, 0, 0), (0, 1, 0), (0, 0, 0.8)], [(0, 2, 1), (0, 1, 3), (1, 2, 3), (2, 0, 3)], hull)
fin.location = (0.9, 0.5, 0.5)
fin.rotation_euler = (0, 0.4, 0)
twin = bpy.data.objects.new("twin", fin.data)
twin.parent = hull
twin.location = (-0.9, 0.5, 0.5)
twin.scale = (-1, 1, 1)
bpy.context.collection.objects.link(twin)
posts = box("posts", (0, 0, 0), (0.1, 0.1, 0.6))
posts.location = (-2, -1, 0)
row = posts.modifiers.new("row", "ARRAY")
row.count = 3
row.relative_offset_displace = (0, 4, 0)
answers["static"] = {"triangles": triangles()}
export("static", export_apply=True)

# ---- A board with a picture of four colors, standing up and facing -Y.
clear()
board = new_object("board", [(-1, 0, 0), (1, 0, 0), (1, 0, 1), (-1, 0, 1)], [(0, 1, 2, 3)])
uv = board.data.uv_layers.new(name="UVMap")
for loop, at in enumerate([(0, 0), (1, 0), (1, 1), (0, 1)]):
    uv.data[loop].uv = at
SIDE = 8
RED, GREEN, BLUE, YELLOW = (1, 0, 0, 1), (0, 1, 0, 1), (0, 0, 1, 1), (1, 1, 0, 1)
picture = bpy.data.images.new("quarters", SIDE, SIDE)
# Blender's pixels begin at the bottom left.
pixels = []
for y in range(SIDE):
    for x in range(SIDE):
        pixels.extend((RED if x < SIDE / 2 else GREEN) if y < SIDE / 2 else (BLUE if x < SIDE / 2 else YELLOW))
picture.pixels = pixels
picture.pack()
material = bpy.data.materials.new("picture")
material.use_nodes = True
tree = material.node_tree
node = tree.nodes.new("ShaderNodeTexImage")
node.image = picture
tree.links.new(node.outputs["Color"], next(n for n in tree.nodes if n.type == "BSDF_PRINCIPLED").inputs["Base Color"])
board.data.materials.append(material)
shown = []
for x, z in ((-0.5, 0.25), (0.5, 0.25), (-0.5, 0.75), (0.5, 0.75)):
    u, v = (x + 1) / 2, z
    o = (int(v * SIDE) * SIDE + int(u * SIDE)) * 4
    shown.append({"at": [x, 0, z], "color": [round(c * 255) for c in picture.pixels[o:o + 4]]})
answers["uv"] = {"shown": shown}
export("uv")

# ---- An armature of one's own, itself moved, turned and scaled; bones along their length; one object bound to them by
# weights and one parented to the last bone.
clear()
data = bpy.data.armatures.new("crane")
crane = bpy.data.objects.new("crane", data)
bpy.context.collection.objects.link(crane)
bpy.context.view_layer.objects.active = crane
bpy.ops.object.mode_set(mode="EDIT")
made = None
for name, head, tail, roll in (
    ("mast", (0, 0, 0), (0, 0, 1), 0.3),
    ("boom", (0, 0, 1), (1.2, 0.3, 1.4), -0.8),
    ("hook", (1.2, 0.3, 1.4), (1.3, 0.3, 0.6), 1.9),
):
    bone = data.edit_bones.new(name)
    bone.head, bone.tail, bone.roll = head, tail, roll
    bone.parent = made
    bone.use_connect = made is not None
    made = bone
bpy.ops.object.mode_set(mode="OBJECT")
skin = box("skin", (-0.2, -0.2, 0), (0.2, 0.2, 1), crane)
arm = box("arm", (0.2, -0.1, 0.9), (1.2, 0.5, 1.5), crane)
for obj, weights in ((skin, {"mast": lambda c: 1.0}), (arm, {"mast": lambda c: 1.2 - c.x, "boom": lambda c: c.x - 0.2})):
    for bone, of in weights.items():
        group = obj.vertex_groups.new(name=bone)
        for v in obj.data.vertices:
            w = max(0.0, min(1.0, of(v.co)))
            if w > 0:
                group.add([v.index], w, "REPLACE")
    obj.modifiers.new("Armature", "ARMATURE").object = crane
weight = box("weight", (-0.1, -0.1, -0.3), (0.1, 0.1, 0.1))
weight.parent = crane
weight.parent_type = "BONE"
weight.parent_bone = "hook"
crane.location = (0.5, -1, 0.25)
crane.rotation_euler = (0, 0, 0.6)
crane.scale = (0.5, 0.5, 0.5)
crane.animation_data_create()
crane.animation_data.action = bpy.data.actions.new("swing")
for frame, mast, boom, hook in ((1, 0, 0, 0), (13, 40, -35, 50), (25, -20, 25, -30)):
    for name, turn in (("mast", (0, mast, 0)), ("boom", (boom, 0, 10)), ("hook", (hook, 0, 0))):
        pose = crane.pose.bones[name]
        pose.rotation_mode = "XYZ"
        pose.rotation_euler = [math.radians(a) for a in turn]
        pose.keyframe_insert("rotation_euler", frame=frame)
bpy.context.scene.frame_start, bpy.context.scene.frame_end = 1, 25


def moving_points(frames, posed, every=1):
    """The vertices on the armature `posed` in the world, or one in `every` of them: at rest, and at each frame."""
    def points():
        bpy.context.view_layer.update()
        graph = bpy.context.evaluated_depsgraph_get()
        out = []
        for obj in sorted((o for o in bpy.data.objects if o.type == "MESH" and o.parent == posed), key=lambda o: o.name):
            shown = obj.evaluated_get(graph)
            out.extend(rounded(shown.matrix_world @ v.co) for v in shown.data.vertices)
        return out[::every]

    posed.data.pose_position = "REST"
    rest = points()
    posed.data.pose_position = "POSE"
    found = {}
    for frame in frames:
        bpy.context.scene.frame_set(frame)
        found[str(frame)] = points()
    bpy.context.scene.frame_set(1)
    return {"rest": rest, "frames": found}


answers["rig"] = {"fps": FPS, **moving_points((1, 7, 13, 25), crane)}
export("rig")


# ---- The standard body, as somebody gets it from the SDK: imported, posed, exported.
def body(name, change_bones=None):
    clear()
    bpy.ops.import_scene.gltf(filepath=BODY)
    armature = next(o for o in bpy.data.objects if o.type == "ARMATURE")
    for stray in [o for o in bpy.data.objects if o.type not in {"ARMATURE", "MESH"} or not o.users_scene]:
        bpy.data.objects.remove(stray)
    if change_bones:
        bpy.context.view_layer.objects.active = armature
        bpy.ops.object.mode_set(mode="EDIT")
        change_bones(armature.data.edit_bones)
        bpy.ops.object.mode_set(mode="OBJECT")

    rest = {b.name: b.matrix_local.copy() for b in armature.data.bones}

    def turn(bone, axis, degrees, move=(0, 0, 0)):
        """Turns a bone about its own joint, about an axis of the body, as the R tool does with X, Y or Z held."""
        bpy.context.view_layer.update()
        pose = armature.pose.bones[bone]
        at = pose.matrix.translation.copy()
        pose.matrix = Matrix.Translation(at + Vector(move)) @ Matrix.Rotation(math.radians(degrees), 4, axis) @ Matrix.Translation(-at) @ pose.matrix

    def key(frame):
        for pose in armature.pose.bones:
            pose.rotation_mode = "QUATERNION"
            pose.keyframe_insert("rotation_quaternion", frame=frame)
            pose.keyframe_insert("location", frame=frame)

    def stand():
        for pose in armature.pose.bones:
            pose.matrix_basis = Matrix.Identity(4)

    armature.animation_data_create()
    actions = {}
    for action, build in (
        ("arm_up", lambda: turn("arm_p0_right_upper", "X", 90)),
        ("crouch", lambda: (
            turn("torso_waist", "X", -20, (0, 0.05, -0.2)),
            turn("torso_2", "Z", 30),
            turn("head_0", "X", 25),
            turn("arm_p0_left_upper", "Y", 60),
            turn("arm_p0_left_fore", "X", 70),
            turn("leg_p0_right_thigh", "X", 80),
            turn("leg_p0_right_calf", "X", -85),
        )),
    ):
        armature.animation_data.action = bpy.data.actions.new(action)
        stand()
        key(1)
        build()
        key(25)
        stand()
        bpy.context.scene.frame_start, bpy.context.scene.frame_end = 1, 25
        found = moving_points((1, 10, 25), armature, 11)
        bpy.context.scene.frame_set(25)
        bpy.context.view_layer.update()
        found["turned"] = {
            b.name: [rounded(r) for r in (b.matrix @ rest[b.name].inverted()).to_3x3()] for b in armature.pose.bones
        }
        actions[action] = found
        bpy.context.scene.frame_set(1)
    answers[name] = {"fps": FPS, "actions": actions}
    export(name)


body("body")


def rolled(bones):
    """The same joints with the bones lying otherwise: each rolled, and each ending somewhere else."""
    for i, bone in enumerate(bones):
        bone.use_connect = False
        bone.tail = bone.head + Vector((0.1 * math.cos(i), 0.1 * math.sin(i * 2.3), 0.12))
        bone.roll = 0.7 * i


body("body-rolled", rolled)

with open(os.path.join(HERE, "expected.json"), "w", encoding="utf-8", newline="\n") as f:
    json.dump(answers, f, separators=(",", ":"))
    f.write("\n")
print("FIXTURES DONE")
