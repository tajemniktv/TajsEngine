"""Read-only import audit regression checks."""
import unittest

from import_scene_audit import compare_bindings, source_keys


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


if __name__ == "__main__":
    unittest.main()
