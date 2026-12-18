"""Read-only import audit regression checks."""
import unittest

from import_scene_audit import compare_bindings, compare_materials, material_factors, source_keys


class BindingAudit(unittest.TestCase):
    def setUp(self):
        self.source = {"meshes": [{"primitives": [{"material": 0}, {}]}], "materials": [{"name": "A"}]}
        self.component = {"mesh": "mesh"}
        self.placements = [(0, {"id": 42, "components": {"static_mesh": self.component}})]
        self.sections = [{"slot": "1"}, {"slot": "2"}]
        self.slots = [{"id": "2", "source_key": "default", "material": "b"},
                      {"id": "1", "source_key": "name:A", "material": "a"}]
        self.assets = {"mesh": ("g", "mesh:index:0", self.sections, self.slots),
                       "a": ("g", "material:name:A"), "b": ("g", "material:default")}

    def audit(self):
        return compare_bindings(self.source, self.placements, self.assets, "g")

    def test_default_and_reordered_slots(self):
        self.assertEqual(self.audit(), dict(default_bindings_checked=2, binding_differences=[]))
        self.sections.reverse()
        self.assertEqual(len(self.audit()["binding_differences"]), 2)

    def test_wrong_group_and_missing_target(self):
        self.assets["a"] = ("other", "material:name:A")
        del self.assets["b"]
        self.assertEqual(len(self.audit()["binding_differences"]), 2)

    def test_ambiguous_slot_or_override(self):
        self.slots.append(self.slots[0])
        self.assertEqual(self.audit()["default_bindings_checked"], 0)
        self.slots.pop()
        self.component["overrides"] = ["a"]
        self.assertEqual(self.audit()["default_bindings_checked"], 0)

    def test_variant_slot_keeps_default_target(self):
        primitive = self.source["meshes"][0]["primitives"][0]
        primitive["extensions"] = {"KHR_materials_variants": {"mappings": [{"material": 1, "variants": [0]}]}}
        self.slots[1]["source_key"] = "name:A/primitive:0"
        self.assertEqual(self.audit()["binding_differences"], [])
        self.slots[1]["material"] = "b"
        self.assertEqual(len(self.audit()["binding_differences"]), 1)

    def test_duplicate_names(self):
        self.assertEqual(source_keys([{"name": "x"}, {"name": "x"}, {}]), ["index:0", "index:1", "index:2"])


class MaterialAudit(unittest.TestCase):
    def test_authored_factors_and_corruptions(self):
        source = {"name": "Paint", "pbrMetallicRoughness": {"baseColorFactor": [.1, .2, .3, .7]},
                  "alphaMode": "MASK", "emissiveFactor": [.25, .5, 1],
                  "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 4}}}
        params = material_factors({})
        params.update(color=[.1, .2, .3], opacity=.7, alpha_cutoff=.5, emission=[.25, .5, 1], emission_strength=4)
        records = [("material:name:Paint", "id", params)]
        def errors():
            return compare_materials({"materials": [source]}, records)["material_differences"]
        self.assertEqual(errors(), [])
        params.update(metallic=0, opacity=1, emission_strength=1)
        self.assertEqual({d["field"] for d in errors()}, {"metallic", "opacity", "emission"})

    def test_volume_and_film_units(self):
        params = material_factors({"extensions": {
            "KHR_materials_volume": {"attenuationDistance": 2.5, "thicknessFactor": .03125},
            "KHR_materials_iridescence": {"iridescenceThicknessMinimum": 135},
            "KHR_materials_anisotropy": {"anisotropyRotation": -.75},
        }})
        self.assertEqual((params["attenuation_distance_m"], params["thickness_m"]), (2.5, .03125))
        self.assertEqual((params["iridescence_thickness_min_nm"], params["iridescence_thickness_max_nm"]), (135, 400))
        self.assertEqual(params["anisotropy_rotation"], -.75)

    def test_specular_workflow_and_implicit_material(self):
        params = material_factors({"extensions": {"KHR_materials_pbrSpecularGlossiness": {"glossinessFactor": .75}}})
        self.assertEqual((params["roughness"], params["metallic"], params["specular_glossiness"]), (.25, 0, True))
        result = compare_materials({}, [("material:default", "id", material_factors({})), ("material:bad", "bad", {})])
        self.assertEqual(result["materials_checked"], 1)
        self.assertEqual(result["material_differences"][0]["asset"], "bad")


if __name__ == "__main__":
    unittest.main()
