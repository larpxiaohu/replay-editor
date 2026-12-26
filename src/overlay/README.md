# Present overlay

The mod controller can call `Overlay::present(host_frame(p), ui)` at the end of its shared Present callback. A controller using separate subscriptions can instead construct a process-lifetime `HostOverlay` and call `attach(api)` after registering its capture callbacks. The host submits the borrowed direct list on the supplied queue before the next call. The renderer restores the entry resource state. A later graphics subscriber must bind its own pipeline state, descriptor heaps and targets.

Return an empty `Ui` from the prepare callback to hide the overlay. For a visible frame, supply an input drain and a paint callback. Both run in the overlay's ImGui context on the render thread. To display a thumbnail, call `renderer.texture` during paint with the image resource and a CPU SRV in a non-shader-visible heap. The returned texture ID lasts one frame. Each in-flight slot supports 256 images and retains their resources through submission. The owner maintains their shader-readable states.

API v1 exposes only a DXGI format. Its adapter accepts RGBA8/BGRA8 as SDR. For RGB10A2 and RGBA16F, supply the active colour space via host_frame or the prepare callback. Missing or unsupported values skip drawing. UI white is 203 cd/m². scRGB uses native linear blending. On SDR and HDR10 surfaces the renderer paints a transparent scRGB layer, decodes the scene pixel, blends in linear Rec.709 and encodes once. Fully transparent pixels retain their original bits. The two intermediate textures follow swapchain size and are reused in queue order.

Pipelines are made on a thread of their own, begun with the first present and shared by all overlays (`pipelines.h`). The driver has taken between 20 ms and 7.6 s for them. Until they are there, and while the two textures for a new picture size are made, frames go without the overlay. Nothing on the present waits. The textures are given back after 30 seconds without anything to draw.

S_OK means the overlay recorded draws. S_FALSE covers hidden, empty and GPU-busy frames, and those before the pipelines are ready. Failed HRESULTs report unsupported targets or initialization/rendering failures. GPU resources are recycled by polling a queue fence from the following Present. Format/device/queue changes retire outstanding work before rebuilding the backend. Resizing uses a fresh RTV and reads the current resource dimensions each frame. Destroying an overlay requires quiesced callbacks and submission of the last host list.

The renderer vendors Dear ImGui v1.92.5, commit `6d910d5487d11ca567b61c7824b0c78c569d62f0`, from [Dear ImGui](https://github.com/ocornut/imgui). The MIT license and bundled component notices are in [LICENSE.txt](../../third_party/imgui/LICENSE.txt) and the upstream source files. The local DX12 backend records atlas uploads on the borrowed list, retains staging resources by frame, reports draw failures and encodes UI colors for the selected swapchain.

Configure this directory standalone with CMake to build `overlay_pixels`. The test uses an offscreen WARP device to read back pixels after resizing and switching between SDR, HDR10 and scRGB, and checks a format change while a GPU fence is pending.

## Typefaces

`Overlay::set_text(text_faces(language))` chooses the typefaces for the editor, for titles in films and for stills. They are Windows' own (Segoe UI, Yu Gothic, Malgun Gothic, YaHei, JhengHei, Segoe UI Symbol), mapped from the Fonts folder. None is shipped: their licence does not allow it. Missing files are skipped. Without any, ImGui's built-in face remains. The language decides which Asian face is asked first. Text size follows the height of the picture.

`ctest -R overlay_letters` checks that every letter of every language file has a shape. `ctest -R editor_pictures` writes the pages at 1080p, ultrawide and 4K as pictures into `editor-pictures` of the build folder.

## Project titles and transitions

Keep a second, render-thread-owned overlay for project content. Register trusted local typefaces with its `add_font` when opening the project. The return value is the font index for a cue, with zero reserved for the built-in face. Resolve stored font names to indices each time the project opens. Supply cue positions and font size as fractions of the output dimensions. Text durations are half-open in project microseconds. When fades overlap, the smaller opacity wins. Stack text cues in vector order above the clip transition.

For preview, draw the outgoing clip, call `compose` from `composition.h`, then paint the editor UI. For export, bind that same composition and project clock to `exporting::Settings::compose`. Use the supplied frame index and rational output frame rate to evaluate project time. Return the compositor HRESULT directly to the session. A busy GPU slot defers the frame and clock step. The controller must submit each list before invoking the renderer again and keep the renderer alive through the last submission.

Transitions include both endpoints. Supply one transition at a given sample. Cross-dissolve takes an opaque incoming picture through a CPU SRV of SDR sRGB-encoded pixels (plain UNORM view). The controller owns its shader-readable state. Replace the outgoing base picture when the dissolve ends. The renderer uses the current target's overlay blending rules. The export capture on this branch accepts SDR RGBA8/BGRA8.
