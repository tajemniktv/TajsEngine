# TajsEngine Lab

Lab is the local project for authoring experiments. Its contents vary by checkout.
Only this guide is tracked here. For a reproducible Cornell scene on a fresh checkout,
use the [rendering fixture](../../tests/fixtures/rendering/README.md) and
[capture instructions](../../docs/DEVELOPMENT.md#capture-and-compare).

If `Lab.tproject` is present, open it from the repository root after a
[Development build](../../docs/DEVELOPMENT.md#choose-a-build).

```powershell
.\cmake-build-clang-development\TajsEngine.exe --editor --open .\projects\Lab\Lab.tproject
```

Keep the descriptor, `Content/` and `Bulk/` together when copying or backing up Lab.
The descriptor selects the startup Level. Content holds authored records and Bulk
holds their geometry and image payloads. Keep original sources for reimport.
Work on a copy when experimenting with a new native format.
