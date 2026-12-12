# Camera capture and override

The Xbox title already exposes the camera used for frame generation through its viewport records. On the layer branch inspected, the lookup is in `apps/xiaohu/src/hooks.rs` (`camera_source`, `camera`). The layout and original title BLAKE3 are in `crates/xiaohu-game/src/hooks.rs` (`HOOKS.viewports`). The projection convention and dispatch cross-check are in `crates/xiaohu-gpu/src/dlssfg.rs` (`Camera`, `View::of_dispatch`).

## Verified layout

| Field | Location and convention |
| --- | --- |
| Supported original title digest | b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93 |
| Active record index | Signed dword at RVA 0xA210D14 if title TLS flags at +0x12D8 intersect 0x26, otherwise 0xA210D10. The host looks up the calling title thread's loader-assigned TLS slot. |
| Record address | Image base + 0xA94BBB0 + 0x730 times index. Accepted index range is 0 through 15. |
| Camera-to-world transform | Record +0xC0, four float4 rows. XYZ are right, up, back, world position. Forward is minus back. |
| Perspective | Record +0x6D0, four floats giving the two depth planes, vertical FOV in degrees, and aspect. Reversed depth can reverse the plane ordering. |

Static disassembly of the cached title DLL independently confirms the array. At RVA 0x1A153 the title forms the selector base. At 0x1A15A through 0x1A17D it copies one 0x730-byte record to a stack destination. At RVA 0x4643A through 0x46451 another consumer reads a vector at record +0xF0, the translation row. These consumers establish that copies of a viewport can already exist when the mod sees Present. Neither establishes the authoritative gameplay camera writer.

## Mod and host boundary

`include/replay_editor/camera.hpp` implements a bounded RVA reader, pose decoding and a checked pose/FOV override on an owned frame copy. `Viewport` contains two extracted blocks. Its C++ memory layout differs from a title record. Supply the original image digest from the loader and the flags on the thread which owns the stable view. A successful copy preserves both clip planes, aspect, and each matrix row's fourth component.

For capture, the host can publish a value copy from its existing render-thread lookup, tagged with the real simulation/render frame and main-view identity. The recorder should consume that copy on the corresponding frame, including with frame generation off. A failed lookup means the camera is unavailable for that frame. A Present thread cannot infer the render thread's TLS selection. Where an upscaler dispatch exists, the existing comparison of planes and FOV can corroborate the sample.

For freecam or playback, submit one pose for the next main view. Freecam's basis columns (right, forward, up) map to the pose rows (right, up, negative forward). Apply the override after the title chooses its gameplay camera and before deriving frustum, projection, view constants and motion vectors. The host must establish this producer site and rebuild the derived state through the normal title path. Clear the request on release, title change, or loss of local single-player eligibility. Resume from that frame's native pose. Camera cuts and timeline seeks need a temporal history reset.

No live override site has been verified. Updating the post-FX viewport at Present could leave visibility, shadows and reprojection on different cameras. Expose live override availability only once the host owns an appropriate pre-cull callback. The standalone synthetic test covers both index selectors, bounds, failed reads, reversed planes, orientation handedness and partial-update rejection. It exercises no game process.

## Scarlett coordinate evidence and mod entry point

In the supported Scarlett executable, the little-endian float4 at RVA 0x616FEE0 is (0, 0, -9.81, 0). At 0x57257D5 the title multiplies it by a direction and horizontally sums the products, then subtracts that component from the vector. The independent vector at 0x61731A0 is (0, 0, -9.8, 0) and is loaded at 0x429CF13. Together with the entity decoder at 0x4DC3790, which tiles X and Y and preserves Z as height, these support negative-Z gravity and a metre-scale world. This physical-scale inference assumes seconds for the dynamics timestep. No measured in-game baseline was available. The viewport stores camera-local right, up and back in world coordinates. Zero editor heading is defined as +Y.

Use replay::freecam::MainViewCamera in replay/freecam/main_view_camera.hpp on a fresh owned main view before derived matrices are built. Pass a drained toggle_freecam edge, normalized controls, monotonic elapsed seconds, and confirmed local single-player status. Release on focus loss, capability loss or teardown and discard pending input from the previous session. Consume the edited view only on success. The host v1 API inspected here exports input and Present but no pre-cull main-view producer. Its raw RVA writer cannot supply ordering or main-view identity. The installed DLL registers through the optional executable export `xiaohu_on_main_view_v1`. The ABI in `include/xiaohu_main_view.h` carries an owned main-view copy, the original title digest and normalized controls. The host commits the result before culling only when the callback returns 1. The installed-DLL test exercises F11 through this callback on a synthetic local host. Live availability depends on a host that implements the export.
