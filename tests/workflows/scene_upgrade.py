"""Exercise explicit CLI migration and recovery in a disposable project."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def verify(exe, root):
    project = root / "Study.tproject"
    destination = root / "Content/Scenes/Main.tscene"
    legacy = root / "Maps/Main.tlevel"

    def run(*args, success=True):
        result = subprocess.run([exe, *args], capture_output=True, timeout=20)
        assert (result.returncode == 0) == success, (args, result.stderr)
        return result.stdout

    run("--project", project, "--init-project", "Study")
    listing = run("--open", project, "--list-entities")
    descriptor = json.loads(project.read_bytes())
    original = json.loads(destination.read_bytes())
    descriptor["schema_version"] = 2
    descriptor["levels_root"] = "Maps"
    descriptor["startup_level"] = descriptor.pop("startup_scene")
    project.write_text(json.dumps(descriptor), encoding="utf-8")
    graph = dict(original["payload"]["graph"], schema_version=3)
    level = {key: original[key] for key in ("id", "name", "revision")}
    level.update(format="tajs-level", schema_version=1, graph=graph, settings=original["payload"]["settings"])
    legacy.parent.mkdir()
    legacy.write_text(json.dumps(level), encoding="utf-8")
    destination.unlink()
    before = project.read_bytes(), legacy.read_bytes()
    run("--open", project, "--list-entities", success=False)
    assert (project.read_bytes(), legacy.read_bytes()) == before and not destination.exists()

    # Simulate interruption after both replacements but before the journal commit marker.
    journal = root / ".tajs-native-transaction"
    journal.mkdir()
    (journal / "journal").write_bytes(b'tajs_native_transaction 1\n"Maps/Main.tlevel" "Content/Scenes/Main.tscene"\n'
                                      b'"Study.tproject" "Study.tproject"\n')
    legacy.rename(journal / "old-0")
    project.rename(journal / "old-1")
    destination.write_bytes(b"partial Scene")
    project.write_bytes(b"partial descriptor")
    preview = run("--project", project, "--preview-scene-upgrade")
    assert b"Main.tscene" in preview and not journal.exists()
    assert (project.read_bytes(), legacy.read_bytes()) == before and not destination.exists()

    assert run("--project", project, "--upgrade-scenes") == preview
    assert not legacy.exists()
    assert json.loads(project.read_bytes())["startup_scene"] == original["id"]
    assert json.loads(destination.read_bytes()) == original
    assert run("--open", project, "--list-entities") == listing
    published = project.read_bytes(), destination.read_bytes()
    run("--project", project, "--upgrade-scenes")
    assert (project.read_bytes(), destination.read_bytes()) == published


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="tajs-upgrade-") as directory:
        verify(Path(sys.argv[1]).resolve(strict=True), Path(directory))
