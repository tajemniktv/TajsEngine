"""Negative controls for GLB scene component and material slot comparisons."""
import copy
import math
import unittest

from import_component_audit import compare_components, compare_variants, verify_group


class ComponentAudit(unittest.TestCase):
    def setUp(self):
        self.document = {
            "scenes": [{"nodes": [0]}],
            "nodes": [{"camera": 0, "name": "lens", "children": [1]},
                      {"extensions": {"KHR_node_visibility": {"visible": False}, "KHR_lights_punctual": {"light": 0}}}],
            "extensions": {"KHR_lights_punctual": {"lights": [
                {"type": "spot", "color": [1, 0, 0], "intensity": 2, "range": 5, "spot": {"innerConeAngle": math.pi/6}}]}},
            "cameras": [{"type": "perspective", "perspective": {"yfov": math.pi/3, "znear": .1}}],
        }
        self.entities = [
            {"id": 9}, {"id": 3, "name": "lens", "parent": 9, "components": {
                "camera": {"vertical_fov_degrees": 60, "near_m": .1, "far_m": 0}, "visibility": {"visible": True}}},
            {"id": 8, "parent": 3, "components": {"light": {"kind": "spot", "color": [1, 0, 0], "intensity": .4252,
                                                           "range_m": 5, "inner_degrees": 30, "outer_degrees": 45},
                                                   "visibility": {"visible": False}}},
        ]

    def test_native_photometry_and_lens(self):
        stats = compare_components(self.document, self.entities)
        self.assertEqual(stats, dict(cameras=1, lights=1, visibility=2, hidden=1))
        for index, key, field, value in ((1, "camera", "vertical_fov_degrees", 45), (1, "camera", "aspect_ratio", 1.5),
                                          (1, "camera", "inherit_clipping", True), (2, "light", "intensity", 2),
                                          (2, "light", "inner_degrees", 0), (2, "visibility", "visible", True)):
            rows = copy.deepcopy(self.entities)
            rows[index]["components"][key][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                compare_components(self.document, rows)

    def test_orthographic_magnitudes_are_half_extents(self):
        self.document["cameras"] = [dict(type="orthographic", orthographic=dict(xmag=2, ymag=1, znear=0, zfar=10))]
        camera = dict(projection="orthographic", near_m=0, far_m=10, orthographic_width_m=4, orthographic_height_m=2)
        self.entities[1]["components"]["camera"] = camera
        compare_components(self.document, self.entities)
        camera["orthographic_width_m"] = 2
        with self.assertRaisesRegex(ValueError, "orthographic_width"):
            compare_components(self.document, self.entities)

    def test_instance_children_do_not_shift_node_correspondence(self):
        self.document["nodes"][0]["extensions"] = {"EXT_mesh_gpu_instancing": {"attributes": {"TRANSLATION": 0}}}
        self.document["accessors"] = [dict(count=1)]
        self.entities.insert(2, dict(id=45, parent=3, components=dict(visibility=dict(visible=True))))
        self.assertEqual(compare_components(self.document, self.entities)["visibility"], 3)
        self.entities[-1]["parent"] = 45
        with self.assertRaisesRegex(ValueError, "parent"):
            compare_components(self.document, self.entities)

    def test_variant_maps_exact_slots_and_keeps_unmapped_choice(self):
        choices = [dict(name="default"), dict(name="red")]
        mesh = {"primitives": [{"extensions": {"KHR_materials_variants": {
            "mappings": [{"variants": [1], "material": 1}]}}}]}
        choice = dict(key="name:red", name="red", materials=[dict(slot="main", material="local-red")])
        payload = dict(material_slots=[dict(id="main")], sections=[dict(slot="main")],
                       material_variants=[dict(key="name:default", name="default", materials=[]), choice])
        self.assertEqual(compare_variants(choices, mesh, payload, {1: "local-red"}), 1)
        with self.assertRaisesRegex(ValueError, "slot mapping"):
            compare_variants(choices, mesh, payload, {1: "foreign-red"})
        payload["material_variants"].pop(0)
        with self.assertRaises(ValueError):
            compare_variants(choices, mesh, payload, {1: "local-red"})

    def test_unreferenced_material_is_distinct_from_missing_required_slot(self):
        self.document.update(materials=[dict(name="unused")], meshes=[dict(primitives=[dict(attributes={})])])
        records = [dict(source=dict(object="scene"), kind="scene", payload=dict(graph=dict(entities=self.entities))),
                   dict(source=dict(object="mesh:index:0"), kind="static_mesh",
                        payload=dict(material_slots=[dict(id="body")], sections=[dict(slot="body")])),
                   dict(source=dict(object="material:default"), kind="material", id="material-id")]
        self.assertEqual(verify_group(self.document, records)["omitted_material_keys"], ["material:name:unused"])
        self.document["meshes"][0]["primitives"][0]["material"] = 0
        with self.assertRaisesRegex(ValueError, "missing default material"):
            verify_group(self.document, records)


if __name__ == "__main__":
    unittest.main()
