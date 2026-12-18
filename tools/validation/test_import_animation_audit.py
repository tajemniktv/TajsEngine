"""Source and native records intentionally authored independently."""
from collections import Counter
import struct
import unittest

from import_animation_audit import compare_clips, compare_mesh, compare_rig, compare_scene, target_of


class AnimationAudit(unittest.TestCase):
    def test_column_major_inverse_bind_reflection_and_stride(self):
        # Non-symmetric rotation plus translation in the last glTF column.
        source = [0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 5, 6, 7, 1]
        reflected = [0, 0, 1, 0, 0, 1, 0, 0, -1, 0, 0, 0, 5, 6, -7, 1]
        other = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2, 0, 0, 1]
        data = struct.pack("<4x16f8x16f", *source, *other)
        doc = {"nodes": [{}, {}], "skins": [{"joints": [1, 0], "inverseBindMatrices": 0}],
               "accessors": [{"type": "MAT4", "count": 2, "componentType": 5126, "bufferView": 0, "byteOffset": 4}],
               "bufferViews": [{"buffer": 0, "byteStride": 72, "byteLength": len(data)}]}
        root = dict(name="", translation=[0]*3, rotation=[0, 0, 0, 1], scale=[1]*3, matrix_authored=False,
                    matrix=[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1], weights=[])
        skin = dict(name="", joints=[1, 0], inverse_bind_matrices=[reflected, other])
        payload = dict(nodes=[root, root], skins=[skin])
        compare_rig(doc, data, payload, Counter())
        skin["joints"] = [0, 1]
        with self.assertRaisesRegex(ValueError, "joints"):
            compare_rig(doc, data, payload, Counter())
        skin["joints"] = [1, 0]
        skin["inverse_bind_matrices"][0] = source
        with self.assertRaisesRegex(ValueError, "inverse binds"):
            compare_rig(doc, data, payload, Counter())

    def test_cubic_rotation_tangents_and_key_times(self):
        data = struct.pack("<2f24f", 0, 1, *([2, 3, 4, 5, 0, 0, 0, 1, 6, 7, 8, 9] * 2))
        doc = {"animations": [{"name": "turn", "samplers": [{"input": 0, "output": 1, "interpolation": "CUBICSPLINE"}],
                               "channels": [{"sampler": 0, "target": {"node": 0, "path": "rotation"}}]}],
               "bufferViews": [{"buffer": 0, "byteLength": len(data)}],
               "accessors": [{"type": "SCALAR", "count": 2, "componentType": 5126, "bufferView": 0},
                             {"type": "VEC4", "count": 6, "componentType": 5126, "bufferView": 0, "byteOffset": 8}]}
        track = dict(target="node", index=0, property="rotation", interpolation="cubic_spline", components=4,
                     times=[0, 1], values=[-2, -3, 4, 5, 0, 0, 0, 1, -6, -7, 8, 9] * 2)
        payload = dict(clips=[dict(key="name:turn", duration_seconds=1, tracks=[track])])
        compare_clips(doc, data, payload, Counter())
        for field, value in (("times", [0, .9]), ("values", [2] + track["values"][1:]), ("interpolation", "step"),
                             ("index", 1), ("components", 3)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                clip = dict(payload["clips"][0], tracks=[dict(track, **{field: value})])
                compare_clips(doc, data, dict(clips=[clip]), Counter())

    def test_animation_pointer_preserves_property_path(self):
        def pointer(path):
            return target_of(dict(path="pointer", extensions={"KHR_animation_pointer": {"pointer": path}}))
        self.assertEqual(pointer("/nodes/4/extensions/KHR_node_visibility/visible"), ("node", 4, "visibility"))
        self.assertEqual(pointer("/materials/7/baseColor/scale"), ("material", 7, "baseColor/scale"))

    def test_scene_binding(self):
        doc = {"nodes": [{"mesh": 0}], "scenes": [{"nodes": [0]}]}
        binding = dict(animation_node=dict(apply_transform=True, index=0), static_mesh=dict(mesh="box"))
        scene = dict(payload=dict(graph=dict(entities=[dict(id=1, components=dict(animation_player=dict(source="rig"))),
                                                       dict(id=2, parent=1, components=binding)])))
        compare_scene(doc, scene, "rig", {0: "box"}, Counter())
        with self.assertRaisesRegex(ValueError, "mesh"):
            compare_scene(doc, scene, "rig", {0: "other"}, Counter())

    def test_split_vertex_skin_aliases_and_morph_deltas(self):
        # Source vertices A/B are reused at reflected native triangle corners A/A/B.
        data = struct.pack("<6f8B8B6f3B", 0, 0, 1, 0, 0, 2, 1, 2, 0, 0, 3, 0, 0, 0, 50, 50, 0, 0, 100, 0, 0, 0,
                           1, 0, 3, 2, 0, 4, 0, 1, 0)
        doc = {"bufferViews": [{"buffer": 0, "byteLength": len(data)}],
               "accessors": [dict(type=shape, count=2 if kind != 4 else 3, componentType=component, bufferView=0,
                                  byteOffset=offset, normalized=kind == 2)
                             for kind, (shape, component, offset) in enumerate((
                                 ("VEC3", 5126, 0), ("VEC4", 5121, 24), ("VEC4", 5121, 32),
                                 ("VEC3", 5126, 40), ("SCALAR", 5121, 64)))]}
        mesh = {"primitives": [{"attributes": {"POSITION": 0, "JOINTS_0": 1, "WEIGHTS_0": 2}, "indices": 4,
                                "targets": [{"POSITION": 3}]}]}

        def native(joint=3, weight=.5, delta=-4):
            return (struct.pack("<III27xI", 1, 0, 0, 3)
                    + b"".join(struct.pack("<3f60x", 0, 0, z) for z in (-1, -1, -2))
                    + struct.pack("<4IB7I", 3, 0, 1, 2, 0, 3, 0, 2, 0, 2, 2, 1)
                    + struct.pack("<IIfIfIf", 3, 1, weight, 2, .5, joint, 1)
                    + struct.pack("<3I9f2IBB", 1, 0, 3, 1, 0, -3, 1, 0, -3, 2, 0, delta, 0, 0, 2, 0))
        compare_mesh(doc, data, mesh, native(), Counter())
        for bad, label in ((native(joint=0), "joint indices"), (native(weight=.2), "joint weights"),
                           (native(delta=4), "morph"), (native()[:-1], "truncated")):
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, label):
                compare_mesh(doc, data, mesh, bad, Counter())


if __name__ == "__main__":
    unittest.main()
