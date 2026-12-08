# ufbx 0.23.1

The unmodified `ufbx.c`, `ufbx.h`, and `LICENSE` were copied from the user's
existing TajsGodot checkout (`thirdparty/ufbx`) for TajsEngine's static FBX
importer. Upstream: <https://github.com/ufbx/ufbx>.

TajsEngine uses the MIT alternative in `LICENSE`. Keep the complete upstream
license with redistributed source or binaries. This is a source dependency;
the importer requires no separate runtime, SDK installation, or converter.

The native staging adapter lives in `engine/assets/fbx.cpp`. Godot importer or
scene code was not copied. Vendored files are excluded from first-party format
and cleanup passes. Upgrade the three upstream files together, recheck their
license/version, and run the FBX import and native persistence tests.

SHA-256 of the copied files:

| File | SHA-256 |
| --- | --- |
| `ufbx.c` | `4a956c26a708e40d82ecb0aeaee54da709d5ba7c144c9642174970059bda7e1d` |
| `ufbx.h` | `f787be529af577efc04f3e3e735844a08556718dbb613d1211c2b313d72895dc` |
| `LICENSE` | `0dd48ebadf52273c736256325c8f078c03c8bb4facee22a4122de0ad3f615391` |
