"""Regression cases for source-to-catalog texture verification."""
import hashlib
import io
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

from import_texture_audit import audit, bindings, compare_binding, image_bytes


class TextureAudit(unittest.TestCase):
    def test_explicit_sampling_and_uv_override(self):
        doc = {"textures": [{"source": 0, "sampler": 0, "extensions": {"EXT_texture_webp": {"source": 1}}}],
               "samplers": [{"wrapS": 33071, "wrapT": 33648, "magFilter": 9728, "minFilter": 9985}]}
        info = {"index": 0, "extensions": {"KHR_texture_transform": {"texCoord": 1, "rotation": .5}}}
        native = dict(texcoord=1, address_u="clamp", address_v="mirror", transform={"rotation": .5},
                      sampling={"magnification": "nearest", "minification": "linear", "mipmaps": "nearest"})

        def compare(image):
            return compare_binding(doc, info, native, ["index:0", "index:1"], image)

        self.assertEqual(compare("texture:index:1"), [])
        native.update(texcoord=0, transform={}, sampling={}, address_v="repeat")
        self.assertEqual(set(compare("texture:index:0")),
                         {"image", "texcoord", "rotation", "magnification", "mipmaps", "address_v"})

    def test_material_workflow_and_omissions(self):
        material = {"normalTexture": {"index": 2}, "pbrMetallicRoughness": {"metallicRoughnessTexture": {"index": 4}},
                    "extensions": {"KHR_materials_pbrSpecularGlossiness": {"diffuseTexture": {"index": 0}},
                                   "KHR_materials_scatter": {"scatterStrengthTexture": {"index": 3}}}}
        self.assertEqual(bindings(material), {"normal_texture": {"index": 2}, "base_color_texture": {"index": 0},
                                             "scatter_texture": {"index": 3}})

    def test_bad_image_ranges(self):
        with self.assertRaises(ValueError):
            image_bytes({"bufferViews": [{"buffer": 0, "byteLength": 5}]}, b"1234", {"bufferView": 0})
        with self.assertRaises(ValueError):
            image_bytes({}, b"", {"uri": "../unrelated.png"})

    def test_stored_content_independent_of_manifest(self):
        buf = io.BytesIO()
        Image.new("RGB", (2, 1)).save(buf, "PNG")
        png = buf.getvalue()
        data = png + b"\0" * (-len(png) % 4)
        doc = json.dumps({"images": [{"bufferView": 0, "mimeType": "image/png"}],
                          "bufferViews": [{"buffer": 0, "byteLength": len(png)}]}).encode()
        doc += b" " * (-len(doc) % 4)
        glb = (struct.pack("<4sIII4s", b"glTF", 2, 28+len(doc)+len(data), len(doc), b"JSON")
               + doc + struct.pack("<I4s", len(data), b"BIN\0") + data)
        manifest = f"5 a.glb {hashlib.sha256(glb).hexdigest()}\n"
        source = dict(group="a", importer="gltf", object="texture:index:0", path="a.glb",
                      fingerprint=hashlib.sha256(manifest.encode()).hexdigest())
        payload = dict(extent=[2, 1], color_space="automatic",
                       image=dict(sha256=hashlib.sha256(png).hexdigest(), bytes=len(png)))
        row = dict(id="image", kind="texture_2d", source=source, payload=payload)
        with tempfile.TemporaryDirectory() as work, patch("project_catalog.documents", return_value=[("", row)]), \
                patch("project_catalog.object_bytes", return_value=png) as read:
            root = Path(work).resolve()
            (root / "a.glb").write_bytes(glb)
            self.assertEqual(next(audit(None, root, None))["differences"], [])
            payload["extent"] = [1, 2]
            self.assertEqual(next(audit(None, root, None))["differences"][0]["reason"], "extent")
            read.return_value = b"bad"
            self.assertEqual(next(audit(None, root, None))["differences"][0]["reason"], "stored content")


if __name__ == "__main__":
    unittest.main()
