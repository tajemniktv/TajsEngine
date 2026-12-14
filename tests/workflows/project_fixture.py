"""Shared access to virtual paths in disposable editor workflows."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from project_catalog import documents, object_bytes, paths, read, seed, set_descriptor, simulate_loss
