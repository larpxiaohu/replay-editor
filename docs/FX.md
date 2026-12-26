# Playback and export effects

The C++17 module in `src/fx` compiles its embedded Shader Model 5 compute kernel at device initialization. Call `Pipeline::initialize` once per D3D12 device, outside the Present callback. Retire previous GPU work before replacing or destroying the pipeline. Production builds link d3d12 and d3dcompiler.

## Playback

Call `Pipeline::record` on an open DIRECT or COMPUTE list before overlay compositing or export readback. Supply linear-light, single-sample textures at source resolution. Resolve MSAA, then call Pipeline::convert with encode=false on a raw (non-sRGB) SRV. Use a floating-point UAV for the linear scRGB result (1.0 = 80 cd/m²), including negative and over-range values. After effects, call convert with encode=true and the target DXGI colour space on a distinct UAV. The conversion uses integer pixel loads before any bilinear filtering. The three accepted spaces are full-range G22/P709 (sRGB), G2084/P2020 (HDR10) and G10/P709 (scRGB). The shader preserves the sampled alpha and leaves HDR values unclamped outside grading. Clamp sampling extends the outermost pixels when shake exposes the frame boundary.

The descriptor table begins at the supplied index in a shader-visible CBV/SRV/UAV heap. Use these contiguous descriptors.

| Offset | View | Contents |
|---|---|---|
| 0 | Texture2D SRV | Current straight-alpha RGBA color |
| 1 | Texture2D SRV | Current minus previous screen position in pixels, +X right and +Y down |
| 2 | Texture2D SRV | Positive linear view depth in R, in focus-distance units |
| 3 | Texture3D SRV | RGB LUT, x=red, y=green, z=blue |
| 4 | Texture2D UAV | Distinct RGBA destination supporting typed UAV stores |

For missing motion, depth or LUT data bind dimension-correct floating-point null SRVs and set the corresponding effect strength to zero. Hardware depth needs reconstruction with the matching projection before use. The mod host Present callback alone does not supply motion or linear depth. Both planes must match the input image in time and screen coordinates. Disable vector blur across cuts. The aperture model uses a 16-tap disk around a center sample and can bleed color across depth discontinuities. Shake translates the sampled image with seeded, smoothly interpolated noise on the timeline. It produces no camera parallax.

`readCube` accepts 3D .cube data with 2–128 samples per axis, optional DOMAIN_MIN/MAX, comments, and titles. Upload the float RGBA texels into a 3D texture with a D3D12 copy footprint, observing row and slice pitches. Copy the file's domains into Settings and supply colors in the LUT's authored color space. Grading clamps lookup coordinates to the LUT domain and interpolates the result with the input by lutMix.

## Export

For motion blur without a velocity buffer, re-export renders equal-duration scene samples centered within one frame's shutter interval. Feed each linear-light sample to `accumulate`. Use consecutive one-based indices and reset to 1 every output frame and at cuts. Slot 2 is the previous RGBA average and slot 4 is the next average. Ping-pong two history textures. Bind a null 2D SRV for the first sample's history. Slot 0 is the new scene sample. Bind typed null 2D and 3D SRVs at 1 and 3. Use R32G32B32A32_FLOAT histories for long exposure sequences to avoid rounding away late samples. Even two samples require two distinct rendered instants to capture movement.

For depth-aware export render spatial effects against each sample's matching depth, with vector shutter and LUT disabled. Accumulate the results, then apply the LUT once to the resolved color. Playback and export should pass the same clip time and shake seed for a repeatable crop.

## Command-list ownership

Both calls bind their heap, compute root signature, pipeline state and root parameters. Rebind the caller's state before later commands that depend on it. The caller owns resource transitions, queue waits, fences and descriptor lifetime. Make all inputs NON_PIXEL_SHADER_RESOURCE and the distinct output UNORDERED_ACCESS. Transition each output before using it as an SRV or copy source. Insert UAV barriers for dependent accesses that stay in UAV state. Keep resources, descriptors and the pipeline alive and immutable until the submission fence passes. Copy or resolve the back buffer to an intermediate if its flags or format preclude sampling. The module never submits a list or waits in Present.

## Standalone verification

From an x64 MSVC developer prompt in the permitted build folder, compile and run the WARP test (substitute the checkout path).

```bat
cl /nologo /EHsc /std:c++17 /W4 /WX src\fx\pipeline.cpp src\fx\cube.cpp tests\fx_warp.cpp /Fe:fx_warp.exe /link dxgi.lib
fx_warp.exe
```

It compiles the shader, dispatches over a non-multiple-of-eight texture, validates pixel readback for HDR identity, shutter averaging, vector blur, focus distance, LUT grading and repeatable shake, and checks valid and truncated .cube streams.

## The picture while editing

`look_pass` draws on the host's Present list with pixel shaders, straight onto the back buffer, in two steps that can each be left out:

1. `focus`, before stills and films take the picture. Half-size circle of confusion from the depth picture, a 64-tap disk gather that keeps a sharp subject free of its background, and a full-size join. Strength 100 % is a radius of 24 pixels at 1080 lines far behind the focus. Distances are measured from the eye, so a subject at the edge of the picture is as sharp as one in the middle.
2. `look`, last of all before the editor's window: colour look, vignette, grain, bars and the frame of the export preset. The film gets the same from the encoder, so this step never reaches a film. An HDR picture is shown as the SDR film would show it; an HDR film has no look, only bars.

Nothing is created or recorded while neither is asked for. The shaders are compiled on a thread of their own; until they are there the picture stays as it is, only an export waits. The host is told through `xiaohu_picture_pass_v1` for as long as a pass runs: it then hands out the depth picture and leaves generated frames out, which would lack the pass.

## Time and weather of a clip

The track `ENVO` of a clip, or of a clip inside a project, holds minute of the day and weather hash (`replay/clip_world.hpp`). 3D Replay puts them in the place of the recorded clock and weather in every `scene_apply_frame`; the host puts the game's own back when the scene ends.
