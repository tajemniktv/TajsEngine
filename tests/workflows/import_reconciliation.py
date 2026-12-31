"""Exercise native import, saved identities and reimport through the project CLI."""
import base64
import copy
import json
import hashlib
import sqlite3
from contextlib import closing
import os
import shutil
import struct
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import project_fixture as catalog

ENGINE = Path(sys.argv.pop(1)).resolve()
FIXTURE = Path(__file__).resolve().parents[1] / "fixtures/rendering/Sources/Textured.gltf"


class ImportReconciliation(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.source = self.root / "Panel.gltf"
        self.project = self.root / "Study.tproject"
        self.model = json.loads(FIXTURE.read_bytes())
        self.primitives = self.model["meshes"][0]["primitives"]
        self.pbr = self.model["materials"][0]["pbrMetallicRoughness"]
        self.cli("--init-project", "Review")

    def cli(self, *args, success=True):
        self.source.write_text(json.dumps(self.model))
        result = subprocess.run([ENGINE, "--project", self.project, *args], timeout=45, text=True,
                                capture_output=True, env=dict(os.environ, TAJSENGINE_DERIVED_DATA=str(self.root / "Cache")))
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def records(self):
        return {r["name"]: r for _, r in catalog.documents(self.project, ENGINE)}

    def variant(self, chart):
        ext = "KHR_materials_variants"
        self.model["extensionsUsed"] = [ext]
        self.model["extensions"] = {ext: {"variants": [{"name": "Alternate"}]}}
        self.primitives[0]["extensions"] = {ext: {"mappings": [{"material": 1, "variants": [0]}]}}
        self.model["materials"].append({"name": "Finish A", "pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0, "texCoord": chart}}})

    def test_explicit_archive_survives_normal_refresh_and_compaction(self):
        folder = self.root / "Upstream"
        folder.mkdir()
        source = folder / "Facade.obj"
        material = folder / "Paint.mtl"
        source.write_text("mtllib Paint.mtl\no Panel\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl Blue\nf 1 2 3\n")
        material.write_text("newmtl Blue\nKd 0.25 0.5 0.75\n")
        self.cli("--import-asset", source, "--project-source")
        initial = self.records()
        scene = initial["Facade"]["id"]
        snapshot = initial["Facade"]["source"]["snapshot"]
        self.assertEqual({e["path"] for e in snapshot}, {"Facade.obj", "Paint.mtl"})
        self.assertFalse((self.root / "Sources").exists())
        self.cli("--set-asset-property", initial["Blue"]["id"], "roughness", "0.375")
        material.write_text("newmtl Blue\nKd 1 0 0\n")
        refresh = ["--reimport-asset", scene]
        # Even a previously archived group must read the changed upstream material.
        self.assertEqual(self.records()["Blue"]["payload"]["parameters"]["color"], [0.25, 0.5, 0.75])
        self.cli(*refresh)
        updated = self.records()
        self.assertEqual(updated["Blue"]["payload"]["parameters"]["color"], [1, 0, 0])
        self.assertEqual(updated["Blue"]["payload"]["parameters"]["roughness"], 0.375)
        with closing(sqlite3.connect(self.project)) as db:
            for entry in snapshot:
                digest = entry["sha256"]
                self.assertEqual(db.execute("SELECT COUNT(*) FROM payloads WHERE owner=? AND object=?", (scene, digest)).fetchone()[0], 1)
            new_digest = hashlib.sha256(material.read_bytes()).hexdigest()
            self.assertEqual(db.execute("SELECT COUNT(*) FROM objects WHERE hash=?", (new_digest,)).fetchone()[0], 0)
        self.assertEqual(updated["Facade"]["source"]["snapshot"], snapshot)
        folder.rename(self.root / "Offline")
        self.cli(*refresh, success=False)
        self.assertEqual(self.records(), updated)
        for operation in ("compact", "verify"):
            subprocess.run([ENGINE, "--storage", operation, self.project], check=True, capture_output=True)
        self.cli("--reimport-asset", initial["Blue"]["id"], "--replay-snapshot")
        self.assertEqual(self.records()["Facade"]["id"], scene)
        self.assertEqual(self.records()["Blue"]["payload"]["parameters"]["color"], [0.25, 0.5, 0.75])
        self.assertEqual(self.records()["Blue"]["payload"]["parameters"]["roughness"], 0.375)

        # Damage only the retained MTL. Native definitions must still open,
        # while storage verification and replay must reject the damaged input.
        current = self.records()
        mtl = next(e for e in current["Facade"]["source"]["snapshot"] if e["path"] == "Paint.mtl")
        with closing(sqlite3.connect(self.project)) as db:
            db.execute("UPDATE objects SET data=zeroblob(bytes) WHERE hash=?", (mtl["sha256"],))
            db.commit()
        self.assertNotEqual(subprocess.run([ENGINE, "--storage", "verify", self.project], capture_output=True).returncode, 0)
        self.cli(*refresh, "--replay-snapshot", success=False)
        self.assertEqual(self.records(), current)

    def test_shared_source_object_is_retained_and_damage_blocks_replay(self):
        image = base64.b64decode(self.model["images"][0]["uri"].split(",")[1])
        digest = hashlib.sha256(image).hexdigest()
        ids = []
        for name in ("Copper", "Tin"):
            path = self.root / (name + ".png")
            path.write_bytes(image)
            self.cli("--import-asset", path, "--project-source")
            record = self.records()[name]
            self.assertEqual(record["source"]["snapshot"][0]["sha256"], digest)
            self.assertEqual(record["payload"]["image"]["sha256"], digest)
            ids.append(record["id"])
        self.assertNotEqual(*ids)
        with closing(sqlite3.connect(self.project)) as db:
            self.assertEqual(set(db.execute("SELECT owner FROM payloads WHERE object=?", (digest,))), {(i,) for i in ids})
            db.execute("DELETE FROM payloads WHERE object=? AND owner=?", (digest, ids[0]))
            db.commit()
        verify = [ENGINE, "--storage", "verify", self.project]
        self.assertNotEqual(subprocess.run(verify, capture_output=True).returncode, 0)
        with closing(sqlite3.connect(self.project)) as db:
            db.execute("INSERT INTO payloads VALUES(?,?)", (ids[0], digest))
            db.execute("UPDATE objects SET data=zeroblob(bytes) WHERE hash=?", (digest,))
            db.commit()
        self.assertNotEqual(subprocess.run(verify, capture_output=True).returncode, 0)
        self.cli("--reimport-asset", ids[0], "--replay-snapshot", success=False)

    def test_obj_sidecar_refresh_keeps_authored_factor(self):
        obj = self.root / "House.obj"
        mtl = self.root / "Facade.mtl"
        obj.write_text("mtllib Facade.mtl\no Roof\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl Tile\nf 1 2 3\n")
        mtl.write_text("newmtl Tile\nPr 0.25\nPm 0.5\n")
        before = self.records()
        preview = self.cli("--import-asset", obj, "--inspect-import")
        for text in ("OBJ", "Facade.mtl", "Roof", "Tile"):
            self.assertIn(text, preview)
        self.assertEqual(self.records(), before)
        self.cli("--import-asset", obj)
        old = self.records()
        self.assertNotIn("snapshot", old["House"]["source"])
        self.assertEqual({e["path"] for e in old["House"]["source"]["inputs"]}, {"House.obj", "Facade.mtl"})
        with closing(sqlite3.connect(self.project)) as db:
            for path in (obj, mtl):
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                self.assertIsNone(db.execute("SELECT 1 FROM objects WHERE hash=?", (digest,)).fetchone())
        self.cli("--set-asset-property", old["Tile"]["id"], "metallic", "0.125")
        mtl.write_text("newmtl Tile\nPr 0.75\nPm 0.5\n")
        self.cli("--reimport-asset", old["House"]["id"])
        params = self.records()["Tile"]["payload"]["parameters"]
        self.assertEqual((params["roughness"], params["metallic"]), (0.75, 0.125))

    def test_fbx_missing_image_requires_retention_and_updates_opacity(self):
        folder = self.root / "Workshop"
        shutil.copytree(FIXTURE.parents[2] / "fbx", folder)
        model = folder / "Workshop.fbx"
        self.cli("--import-asset", model)
        first = self.records()
        material = first["Painted"]
        self.cli("--set-asset-property", material["id"], "roughness", "0.375")
        before = self.records()
        model.write_text(model.read_text().replace('"A", 0.25', '"A", 0.5'))
        (folder / "Textures/Colors.tga").rename(self.root / "Original.tga")
        refresh = ["--reimport-asset", first["Workshop"]["id"], "--allow-missing-textures"]
        binding = "field:material:name:Painted:base_color_texture"
        self.assertIn(binding, self.cli(*refresh, success=False))
        self.assertEqual(self.records(), before)
        self.cli(*refresh, "--import-choice", binding, "local")
        saved = self.records()["Painted"]["payload"]["parameters"]
        self.assertEqual(saved["base_color_texture"], material["payload"]["parameters"]["base_color_texture"])
        self.assertEqual((saved["opacity"], saved["roughness"]), (0.5, 0.375))

    def test_pbrt_changed_line_identity_requires_confirmation(self):
        source = self.root / "Wall.pbrt"
        text = (FIXTURE.parents[1] / "reference/Cornell.pbrt").read_text()
        source.write_text(text)
        self.cli("--import-asset", source, "--project-source")
        initial = self.records()
        self.cli("--set-asset-property", initial["White"]["id"], "metallic", "0.125")
        before = self.records()
        source.write_text(text.replace("0.72 0.72 0.72", "0.25 0.5 0.75"))
        refresh = ["--reimport-asset", initial["Wall"]["id"]]
        self.assertIn("Index-only identity", self.cli(*refresh, success=False))
        self.assertEqual(self.records(), before)
        self.cli(*refresh, "--allow-index-matches")
        params = self.records()["White"]["payload"]["parameters"]
        self.assertEqual(params["metallic"], 0.125)
        self.assertEqual(params["color"], [0.25, 0.5, 0.75])

    def test_format_reviews(self):
        png = self.root / "Albedo.png"
        png.write_bytes(base64.b64decode(self.model["images"][0]["uri"].split(",")[1]))
        sky = self.root / "Sky.pfm"
        sky.write_bytes(b"PF\n2 1\n-1.0\n" + struct.pack("<6f", 1, 0, 0, 0, 1, 0))
        fixtures = FIXTURE.parents[2]
        for path, label in [(fixtures / "fbx/Workshop.fbx", "FBX"),
                            (fixtures / "rendering/reference/Cornell.pbrt", "PBRT"),
                            (png, "Compression"), (sky, "Environment")]:
            with self.subTest(path=path):
                before = self.records()
                preview = self.cli("--import-asset", path, "--inspect-import", "--project-source")
                self.assertIn(label, preview)
                self.assertNotIn("Blocked", preview)
                self.assertEqual(self.records(), before)
                self.cli("--import-asset", path, "--project-source")
                record = self.records()[path.stem]
                self.cli("--reimport-asset", record["id"])
                self.assertEqual(self.records()[path.stem]["id"], record["id"])
        subprocess.run([ENGINE, "--storage", "verify-meshes", self.project], check=True, capture_output=True)
        subprocess.run([ENGINE, "--storage", "verify", self.project], check=True, capture_output=True)

    def test_update_untouched_field_on_edited_material(self):
        self.pbr.update(roughnessFactor=0.25, metallicFactor=0.5)
        self.cli("--import-asset", self.source)
        old = self.records()
        self.cli("--set-asset-property", old["Painted metal"]["id"], "metallic", "0.125")
        self.pbr["roughnessFactor"] = 0.75
        self.cli("--reimport-asset", old["Panel"]["id"])
        material = self.records()["Painted metal"]
        self.assertEqual(material["id"], old["Painted metal"]["id"])
        params = material["payload"]["parameters"]
        self.assertEqual((params["roughness"], params["metallic"]), (0.75, 0.125))

    def test_reject_incompatible_variant_before_save(self):
        self.variant(1)
        before = self.records()
        error = self.cli("--import-asset", self.source, success=False)
        for part in ("Alternate", "Painted perforated panel", "base_color_texture", "UV1"):
            self.assertIn(part, error)
        self.assertEqual(before, self.records())
        self.primitives[0]["attributes"]["TEXCOORD_1"] = 2
        self.cli("--import-asset", self.source)
        self.assertIn("Finish A", self.records())

    def test_conflict_requires_decision_and_reset_follows_source(self):
        self.pbr.update(roughnessFactor=0.25, metallicFactor=0.5)
        self.cli("--import-asset", self.source)
        mid = self.records()["Painted metal"]["id"]
        self.cli("--set-asset-property", mid, "metallic", "0.125")
        edited = self.records()
        self.pbr.update(roughnessFactor=0.75, metallicFactor=0.625)
        refresh = ["--reimport-asset", edited["Panel"]["id"]]
        field = "field:material:name:Painted metal:metallic"
        self.assertIn(field, self.cli(*refresh, success=False))
        self.assertEqual(self.records(), edited)
        self.cli(*refresh, "--import-choice", field, "local")
        self.cli(*refresh)
        params = self.records()["Painted metal"]["payload"]["parameters"]
        self.assertEqual((params["roughness"], params["metallic"]), (0.75, 0.125))
        self.cli("--reset-asset-property", mid, "metallic")
        self.assertEqual(self.records()["Painted metal"]["payload"]["parameters"]["metallic"], 0.625)
        self.pbr["metallicFactor"] = 0.875
        self.cli(*refresh)
        self.assertEqual(self.records()["Painted metal"]["payload"]["parameters"]["metallic"], 0.875)

    def test_review_and_borrowed_targets_are_read_only(self):
        self.cli("--import-asset", self.source)
        library = self.records()
        self.source = self.root / "Building.gltf"
        self.variant(0)
        self.model["meshes"][0]["name"] = "Wall"
        self.model["materials"][0]["name"] = "Borrowed finish"
        self.model["images"][0]["name"] = "Borrowed mask"
        material = library["Painted metal"]
        mask = library["Base color and cutout"]
        args = ["--import-asset", self.source, "--project-source",
                "--import-choice", "map:material:name:Borrowed finish", material["id"],
                "--import-choice", "map:texture:name:Borrowed mask", mask["id"]]
        self.assertIn("Reference only", self.cli(*args, "--inspect-import"))
        self.assertEqual(self.records(), library)
        self.assertFalse((self.root / "Sources").exists())
        self.cli(*args)
        saved = self.records()
        scene = saved["Building"]["id"]
        self.pbr["roughnessFactor"] = 0.25
        self.source = self.root / "Relocated.gltf"
        before = self.records()
        self.assertIn("Hierarchy changed", self.cli("--relink-source", scene, self.source, success=False))
        self.assertEqual(self.records(), before)
        self.cli("--relink-source", scene, self.source, "--import-choice", "hierarchy", "replace")
        self.cli("--reimport-asset", scene)
        saved = self.records()
        self.assertNotIn("Borrowed finish", saved)
        self.assertNotIn("Borrowed mask", saved)
        self.assertEqual(saved["Wall"]["payload"]["material_slots"][0]["material"], material["id"])
        self.assertEqual(saved["Finish A"]["payload"]["parameters"]["base_color_texture"]["texture"], mask["id"])
        for name, old in library.items():
            self.assertEqual(old, saved[name], name)

    def test_hierarchy_preview_identifies_changed_added_and_removed_members(self):
        self.cli("--import-asset", self.source)
        before = self.records()
        self.model["nodes"][0]["translation"] = [3, 0, 0]
        self.model["nodes"][1]["name"] = "New panel"
        refresh = ["--reimport-asset", before["Panel"]["id"]]
        preview = self.cli(*refresh, "--inspect-import")
        for member in ("Changed · Left panel", "Removed · Right panel", "Added · New panel"):
            self.assertIn(member, preview)
        self.assertEqual(self.records(), before)
        self.cli(*refresh, "--import-choice", "hierarchy", "preserve")
        self.assertEqual(self.records()["Panel"]["payload"]["graph"], before["Panel"]["payload"]["graph"])
        self.cli(*refresh, "--replace-imported-hierarchy")
        names = {node["name"] for node in self.records()["Panel"]["payload"]["graph"]["entities"]}
        self.assertIn("New panel", names)
        self.assertNotIn("Right panel", names)
        self.cli(*refresh, "--replace-imported-hierarchy")

    def test_rename_requires_an_explicit_continuation(self):
        self.cli("--import-asset", self.source)
        before = self.records()
        material = before["Painted metal"]
        refresh = ["--reimport-asset", before["Panel"]["id"]]
        self.model["materials"][0]["name"] = "New finish"
        self.pbr["roughnessFactor"] = 0.375
        key = "map:material:name:New finish"
        self.assertIn(key, self.cli(*refresh, success=False))
        self.assertIn("Decision no longer applies", self.cli(*refresh, "--import-choice", key, "invalid", success=False))
        self.assertEqual(self.records(), before)
        self.cli(*refresh, "--import-choice", key, "match:" + material["id"])
        self.cli(*refresh)
        after = self.records()
        self.assertNotIn("New finish", after)
        self.assertEqual(after["Painted metal"]["id"], material["id"])
        self.assertEqual(after["Painted metal"]["payload"]["parameters"]["roughness"], 0.375)

    def test_index_confirmation_is_specific_to_one_revision(self):
        del self.model["materials"][0]["name"]
        self.cli("--import-asset", self.source)
        refresh = ["--reimport-asset", self.records()["Panel"]["id"]]
        key = "map:material:index:0"
        self.pbr["roughnessFactor"] = 0.25
        self.assertIn(key, self.cli(*refresh, success=False))
        self.cli(*refresh, "--import-choice", key, "owned")
        self.cli(*refresh)
        self.pbr["roughnessFactor"] = 0.75
        self.assertIn(key, self.cli(*refresh, success=False))

    def test_measured_normal_reopens_and_reports_mixed_use(self):
        self.cli("--import-asset", self.source)
        original = self.records()
        image = original["Normal pattern"]
        texture = image["id"]
        self.cli("--set-asset-property", texture, "texture.compression", "normal_error")
        self.cli("--set-asset-property", texture, "texture.normal_limit", "0")
        saved = self.records()["Normal pattern"]["payload"]
        self.assertEqual(saved["normal_selection"]["limit_degrees"], 0)
        self.assertEqual(saved["compression"], "none")
        self.cli("--set-asset-property", texture, "texture.normal_limit", "181", success=False)
        self.assertEqual(saved, self.records()["Normal pattern"]["payload"])
        self.cli("--reset-asset-property", texture, "texture.normal_limit")
        self.assertEqual(self.records()["Normal pattern"]["payload"]["normal_selection"]["limit_degrees"], 5)
        self.cli("--set-asset-property", texture, "texture.normal_limit", "0")
        self.cli("--set-material-texture", original["Painted metal"]["id"], "occlusion_texture", texture)
        self.assertIn("Normal pattern switched to Auto. Requires a dedicated normal texture.", self.cli("--reimport-textures"))
        refreshed = self.records()["Normal pattern"]
        self.assertEqual(refreshed["id"], texture)
        self.assertEqual(refreshed["payload"]["image"], image["payload"]["image"])
        self.assertNotIn("normal_selection", refreshed["payload"])
        self.assertFalse(refreshed["payload"]["compression_override"])

    def test_reference_repair_and_explicit_clear(self):
        self.model["images"][2]["uri"] = "Missing.png"
        self.cli("--import-asset", self.source, success=False)
        self.cli("--import-asset", self.source, "--allow-missing-textures")
        old = self.records()
        mid = old["Painted metal"]["id"]
        refresh = ["--reimport-asset", old["Panel"]["id"]]
        self.cli("--clear-material-texture", mid, "emissive_texture")
        (self.root / "Missing.png").write_bytes(base64.b64decode(self.model["images"][0]["uri"].split(",")[1]))
        field = "field:material:name:Painted metal:normal_texture"
        self.assertIn(field, self.cli(*refresh, success=False))
        self.cli(*refresh, "--import-choice", field, "source")
        params = self.records()["Painted metal"]["payload"]["parameters"]
        self.assertTrue(params["normal_texture"]["texture"])
        self.assertFalse(params.get("emissive_texture"))
        (self.root / "Missing.png").write_bytes(b"corrupt")
        before = self.records()
        self.cli(*refresh, success=False)
        self.assertEqual(before, self.records())

    def test_explicit_slot_match_survives_repeat_with_identical_geometry(self):
        self.variant(0)
        self.primitives.append(copy.deepcopy(self.primitives[0]))
        self.cli("--import-asset", self.source)
        before = self.records()
        mesh_name = "Painted perforated panel"
        slots = [section["slot"] for section in before[mesh_name]["payload"]["sections"]]
        self.assertNotEqual(*slots)
        self.pbr["roughnessFactor"] = 0.125
        refresh = ["--reimport-asset", before["Panel"]["id"]]
        keys = [f"slot:name:{mesh_name}:{i}" for i in range(2)]
        self.assertIn(keys[0], self.cli(*refresh, success=False))
        self.cli(*refresh, "--import-choice", keys[0], slots[1], "--import-choice", keys[1], slots[0])
        for repeat in range(2):
            saved = self.records()[mesh_name]["payload"]
            self.assertEqual([section["slot"] for section in saved["sections"]], slots[::-1], repeat)
            self.cli(*refresh)

    def test_variant_slot_follows_triangle(self):
        self.variant(0)
        # Split the fixture's quad into (0,1,2) and (0,2,3) with different variant targets.
        self.model["accessors"][4]["count"] = 3
        self.model["accessors"].append(dict(self.model["accessors"][4], byteOffset=6))
        self.model["materials"].append(dict(self.model["materials"][1], name="Finish B"))
        second = copy.deepcopy(self.primitives[0])
        second["indices"] = 5
        second["extensions"]["KHR_materials_variants"]["mappings"][0]["material"] = 2
        self.primitives.append(second)
        self.cli("--import-asset", self.source)
        records = self.records()
        path, mesh = next((p, r) for p, r in catalog.documents(self.project, ENGINE) if r["kind"] == "static_mesh")
        chosen = mesh["payload"]["material_slots"][0]
        chosen["material"] = records["Finish A"]["id"]
        chosen["name"] = "Painted first triangle"
        fixture = self.root / "edit.json"
        fixture.write_text(json.dumps(mesh))
        subprocess.run([ENGINE, "--storage", "fixture", self.project, fixture, path], check=True, timeout=30)
        self.primitives.reverse()
        self.cli("--reimport-asset", records["Panel"]["id"])
        saved = self.records()[mesh["name"]]["payload"]
        self.assertEqual(saved["sections"][1]["slot"], chosen["id"])
        self.assertIn(chosen, saved["material_slots"])
        self.assertIn({"slot": chosen["id"], "material": chosen["material"]},
                      saved["material_variants"][0]["materials"])


if __name__ == "__main__":
    unittest.main()
