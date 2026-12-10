# Frame-generation presentation

Frame generation uses the signed AMD FSR SDK provider through its D3D12 proxy
swapchain. SDK 2.4.0 headers and runtime checksums are pinned by the build. The
provider selects its supported implementation for the GPU; the engine reports
that provider instead of treating the SDK version as hardware capability.

`SwapChain` owns the presentation proxy, effect context and UI target. The native
DXGI path remains available if the proxy cannot be created. Turning the project
setting off keeps ordinary presentation and disables interpolation. A missing or
failed provider is exposed in presentation status and logged when requested.

## Scene and UI contract

The rendered viewport can occupy a rectangle inside a larger editor window. The
scene is drawn into the full-window backbuffer, and `generationRect` identifies
the viewport. Its width and height must match the rendered/upscaled output;
depth and motion cover that entire viewport starting at texture origin `(0,0)`.

Frame-generation inputs are independent of upscaling. Native-resolution frames
can generate presentation frames with FSR upscaling disabled. Input depth is
forward-Z, motion is `previousUV-currentUV`, and the SDK receives the pixel scale,
jitter cancellation flag, camera position/basis, clipping planes, field of view,
frame duration and discontinuity reset. Orthographic and diagnostic views do not
provide eligible frame-generation inputs.

Editor chrome, menus, selection outlines and transform gizmos are supplied as a
separate display-encoded, premultiplied RGBA texture. The proxy composes this UI
over both real and generated frames. Its internal UI double buffering permits
the application's UI target to be reused after `Present()` returns.

The UI compositor retains painter order. At the viewport image it erases the
earlier canvas by the image's rounded coverage and adds the premultiplied viewport
overlay. Subsequent toolbar/menu/text commands paint normally. The scene-only
pass uses the full rectangular scene image; the UI's corner coverage preserves
the original editor rounding without feeding chrome into interpolation. Scene,
UI and ordinary composition use distinct fenced vertex and descriptor storage.

## Lifetime and pacing

Preparation records onto the engine's direct command list. Interpolation also
uses the game queue (`allowAsyncWorkloads=false`); the proxy owns generation
dispatch, UI composition, presentation queues and pacing. The engine uses the
proxy's frame-latency waitable object rather than adding a second presentation
timer for generated frames.

Prepare and Present serialize access to the effect context. The provider's
synchronous generation callback executes inside Present's lock. Frame IDs
advance for every actual application presentation, and skipped preparation,
viewport changes, long frame gaps and explicit resets invalidate interpolation
history. A failed generation callback supplies zero generated outputs.

Disabling or resizing disables the callback, unregisters UI and drains the
proxy's presentation work before releasing resources. The engine's direct queue
fence alone cannot retire those presentation queues. Effect and swapchain
contexts include the required API version structures; PrepareV2 is used.

## Validation

`tests/ui_composition.cpp` compares ordinary UI against separately rendered scene
and UI layers, including rounded corners, premultiplied overlays, text and an
overlapping translucent panel. It records both layers in one submission to catch
descriptor or vertex storage aliasing.

`tests/frame_generation.cpp` opens a real HWND and runs the signed presentation
proxy with an offset viewport and HUD. It checks generated dispatches, disable,
re-enable, resize and retirement with D3D12 API validation. Missing providers use
skip code 77; creation/prepare/dispatch errors fail the gate. Deploy the signed
providers beside the test executable with `tajs_fsr_runtime` before running it.

`tools/validation/frame_generation_editor.py` copies a native project into an
isolated directory and drives its real editor. The workflow moves the camera
through the normal viewport update path, opens an overlapping popup, maximizes
and restores the window, disables the project setting while moving, and enables
it again. UI-script telemetry records generated dispatch counts and active state.
It does not establish an increased monitor refresh count or perceptual quality;
those require display/visual measurements.

The UI test harness's `camera-step` command takes forward/right/up distances in
meters followed by yaw/pitch radians. It changes only the current viewport
camera, through the same movement methods used by normal navigation.

## Primary references

- [AMD FSR Frame Generation API, composition and resource lifetime](https://gpuopen.com/manuals/fsr_sdk/techniques/frame-interpolation-api/)
- [AMD FSR interpolation swapchain and pacing](https://gpuopen.com/manuals/fsr_sdk/techniques/frame-interpolation-swap-chain/)
- [Pinned public SDK source](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/7539ae8b6568ad29ed78a753404351daf3b5cca7)

The TajsGodot D3D12 integration provided the initial reference for the native
provider/proxy boundary. The editor implementation adds separate UI composition,
viewport offsets, explicit API-version negotiation and independent presentation
retirement.
