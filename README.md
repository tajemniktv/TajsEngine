# Taj's Engine

TajsEngine is a personal Windows x64 game engine and editor built on Direct3D 12.
Author a Scene in the editor, try unsaved changes with Play-in-Editor, then stop
and keep editing. Inspect how the renderer produces an image or capture the same
Scene offscreen.

The engine is in active development with no public release planned. Native project,
Scene and asset formats can change between revisions. Keep a backup of projects you care about.

## Build and launch

Use an x64 Visual Studio Developer PowerShell in the repository root. You'll need
the Windows SDK, Visual Studio C++ and Clang tools for Windows, CMake 4.4 or newer,
Git, Ninja and Python 3. The default Development preset targets Zen 3.
For baseline x64 or an offline build, see [Development](docs/DEVELOPMENT.md).

```powershell
python tools/tajs.py build --preset development
.\cmake-build-clang-development\TajsEngine.exe
```

The first configure downloads pinned graphics packages. The renderer requires
Shader Model 6.8, Resource Binding Tier 3 or higher and D3D12 enhanced barriers. Run the executable with `--graphics-info` to check your adapter.

## Try a Scene

Launch without arguments to choose a project. To explore a small example,
open the Cornell box from the [rendering fixture](tests/fixtures/rendering).
Copy the project first if you plan to save changes.

```powershell
.\cmake-build-clang-development\TajsEngine.exe --editor --open .\cmake-build-clang-development\tests\rendering\Lab.tproject
```

1. Select an object in the Outliner and press **F** to frame it.
2. Hold the right mouse button to look around and scroll while holding it to adjust fly speed.
   Move with **WASD** and **Q/E**. Scroll up or right to dolly forward, down or left to dolly back.
   Middle-drag to orbit the selection or, with nothing selected, the surface under the pointer.
3. Edit the transform in Details or drag a viewport handle. Distances default to
   meters. You can also enter values such as `12 mm` or `1.5 km`.
4. Open Content with **Ctrl+Space** to browse assets. Open a material to edit it.
5. Use **Ctrl+Z** to undo. Open the save status at the bottom of the window and
   choose **Save All** to publish all dirty project documents, including closed tabs.

Closing a tab keeps its draft for the session. Reopen the document to continue
editing. Editor preferences use **Apply**. Drag a panel tab to the left, right
or bottom edge to dock it. Drag a detached document tab back to the document strip.

To start without a Scene, choose **Start in project overview** on the startup
document in Content. The overview lists available Scenes and recently opened
documents from the current session. Select **Engine Content** for read-only
primitives and defaults. Duplicate an item into the project to customize it.

Use **Add content** in Content to import one or more files, or drop them into
Content together. Choose a destination inside a content root. Import creates
missing folders and groups each new model's Scene, meshes, materials and
textures under the model name. If a file fails, the remaining imports continue.

Import saves editable native assets. Keep the original files if you want
to update those assets later. **Reimport** reviews changes from the original.
Choose **Reimport from File…** to select a replacement. See [import review](docs/DEVELOPMENT.md#inspect-a-model-or-image-import).

To try linked editing, import a single model. Choose
**Place in Scene**, then drag the imported Scene into the viewport for a second
copy. Select a mesh inside one copy and change its material slot in Details.
That assignment affects only this copy. **Edit Source in Context** changes the
shared Scene, while editing a material asset changes every use of that material.

Imported and hand-authored materials use the same inspector. Choose **Hair**
under **Shading model** for fibers. The mesh tangent should follow the strand.
Increase **Absorption** to darken individual RGB channels. Adjust longitudinal
roughness to spread highlights along a strand and azimuthal roughness to spread
them around it. Choose **Surface** to return to the previous surface settings.
For imported geometry and conversion limits, see [Materials and curves](docs/ARCHITECTURE.md#materials-and-curves).

Choose **Terrain** in the viewport mode menu and point at a visible terrain to
sculpt or paint. **Escape** cancels the stroke. Use **Navigation** to set bake
bounds and exclusions, preview walkable samples, then bake and save the Scene.
**Collision Walk** uses the Scene's collision surfaces and is available from the
same menu. The camera menu previews authored views. **Exit preview** returns to
the editor camera.

In **Settings → Project**, search for a setting or one of its choices. **Modified**
shows values that differ from their defaults. If a choice is inactive, the panel
explains what would enable it. Turning a feature off preserves its method and quality settings. Use the reset button beside a changed setting to restore its default.

To try ray-traced shadows, enable **Direct shadows** and select **Ray Tracing**
in **Shadows**. Rays use software traversal on the GPU. Hardware ray tracing
is unavailable. Change primary visibility separately in **Geometry**.
Use **Path Reference** to set its own sampling limits and seed. Diagnostics shows the
active providers, geometry still building, and any meshes using a binary fallback.

Choose **Capture → Compare renderers** in an Edit viewport. Try raster and
software rays on the same unsaved Scene, then use **Open last comparison** to
inspect a pixel on both images. You can [replay the comparison](docs/DEVELOPMENT.md#compare-renderers)
after the Scene changes, even without the original project.

## Play a Scene

Scene editing starts with animation playback paused. Select a player and use
**Play preview** in Details to inspect an individual clip. Choose **Simulate**
in the viewport footer to run the Scene's automatic animations, cloth physics,
particles and sky clock with the editor camera and no gameplay controller.
**Stop** discards the simulation and restores your editing view.

Press **Ctrl+F5** or choose **Play Scene** in the viewport footer. Each run
starts a fresh Play World with current unsaved edits, including edits to linked
Scenes. Click an entity in the viewport or Outliner to inspect its live state.
The Play Inspector is read-only. You can edit the original Scene in another
viewport. **Esc** or **Stop** returns to Edit and discards the run.

Play starts at the active Scene Camera. Right-drag to look, fly with **WASD**,
move down and up with **Q/E**, and hold **Shift** to move faster. Choose
**Play Scene with Collision Walk** for a player that collides with the Scene.
Choose **Play Scene without a player** in the project menu to observe the
running Scene with no gameplay controls or HUD. Ordinary Play also starts
this way if the Scene has no active Camera.

Press **F8** or **Detach view** to move an observer independently. Fly the
observer with the arrow keys and **Page Up/Down** and right-drag to look.
Keep steering the player with **WASD** and middle-drag. **F8** returns to
the player. Spatial audio follows the player while you observe.

With a player, press **F1** to open Play controls. Use **Tab** and **Enter** or the
mouse to change lights, adjust intensity, or switch between English and Polish.
The simulation keeps running. **Esc** dismisses the controls first. Press
**N** to crossfade to the next animation on players with multiple clips.

With the panel open, **F5** saves a checkpoint and **F9** restores it.
The checkpoint lasts until you stop Play. It includes the camera, light
changes, animation progress, sky clock and particle time. Restoring starts
physics and cloth simulation afresh.

Try [Winter Courtyard](tests/fixtures/rendering/Content/Levels/WinterCourtyard.tscene)
to see which changes survive a restore while snow falls and the banners move.

To preview spatial audio, drop a mono PCM16 WAV (8–96 kHz, up to 16 MiB)
into the Play viewport. The sound loops at a fixed point three metres
ahead of your starting position at the time of the drop. Move around to
hear the change. **F2** stops the sound. Dropping another WAV replaces it.
The preview stays in memory and leaves the project unchanged.

Developers can also [check a saved project outside the editor](docs/DEVELOPMENT.md#check-a-saved-project).
Exporting a standalone game from the editor is not yet supported.

## Working on the engine

- [Design](docs/DESIGN.md) defines the engine's goals, shared vocabulary and intended behavior.
- [Materials](docs/DESIGN.md#tajsmaterials), [textures](docs/DESIGN.md#texture-and-material-ownership) and [import mappings](docs/DESIGN.md#source-mapping) specify how source values reach a surface.
- [Architecture](docs/ARCHITECTURE.md) explains who owns state and how edits reach a frame.
- [Development](docs/DEVELOPMENT.md) covers builds, tests, diagnostics and benchmarks.
- [Conventions](docs/CONVENTIONS.md) covers first-party code and tests.
- [Project storage](docs/DEVELOPMENT.md#project-storage) covers conversion, verification and compaction.
