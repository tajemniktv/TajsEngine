"""Source audit controls with independently specified native corner records."""
import struct
import unittest

import numpy as np

from import_mesh_audit import accessor, compare_section, corners


class MeshAudit(unittest.TestCase):
    def test_reflection_and_wrong_corners(self):
        points = [(0, 0, 2), (1, 0, 2), (0, 1, 2)]
        data = b"".join(struct.pack("<3fI", *point, 0) for point in points)
        doc = {"bufferViews": [{"buffer": 0, "byteLength": 48, "byteStride": 16}],
               "accessors": [{"type": "VEC3", "componentType": 5126, "count": 3, "bufferView": 0}]}
        vertices = np.zeros((3, 18))
        vertices[:, :3] = [(0, 0, -2), (1, 0, -2), (0, 1, -2)]

        def check(indices):
            return compare_section(doc, data, {"attributes": {"POSITION": 0}}, 2, vertices, np.array(indices))

        self.assertEqual(check([0, 2, 1])["differences"], {})
        self.assertIn("POSITION", check([0, 1, 2])["differences"])
        self.assertIn("error", check([0, 2]))
        vertices[2, 2] = 2
        self.assertEqual(check([0, 2, 1])["differences"]["POSITION"]["corner"], 1)

    def test_sparse_normalized_bytes(self):
        doc = {"bufferViews": [{"buffer": 0, "byteLength": 1}, {"buffer": 0, "byteLength": 2, "byteOffset": 1}],
               "accessors": [{"type": "VEC2", "componentType": 5120, "count": 2, "normalized": True,
                              "sparse": {"count": 1, "indices": {"bufferView": 0, "componentType": 5121},
                                         "values": {"bufferView": 1}}}]}
        np.testing.assert_array_equal(accessor(doc, bytes([1, 128, 127]), 0), [[0, 0], [-1, 1]])

    def test_topologies(self):
        indices = np.arange(4)
        self.assertEqual(corners(indices, 5)[1].tolist(), [0, 2, 1, 1, 2, 3])
        self.assertEqual(corners(indices, 6)[1].tolist(), [0, 2, 1, 0, 3, 2])
        self.assertEqual(corners(indices, 2)[1].tolist(), [0, 1, 1, 2, 2, 3, 3, 0])


if __name__ == "__main__":
    unittest.main()
