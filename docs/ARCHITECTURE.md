# Replay Editor architecture

Design baseline for Redemption Editor 1.1.0 (201910a) on the Xbox Series title running under Xiaohu. This is a porting specification. Capability availability must come from the installed host and the running title build. File dispositions below describe intended reuse, not implementation status.

## Runtime and module boundaries

Ship one x64 C++17 ReplayEditor.dll in a Xiaohu mods directory. C++17 keeps the existing editor models, interpolation, codecs and ImGui code portable with minimal translation. Rust owns the layer. Its only dependency edge into the editor is a versioned C ABI. Keep third-party runtime DLLs and resources in a private package directory so the mods loader does not discover them as independent mods. Use the existing filename deduplication and XIAOHU_NO_MODS behavior in apps/xiaohu/src/mods.rs.

| Owner | Inputs and outputs | Port decision and parity target |
|---|---|---|
| re-hostapi, re-build | Layer services → C host table → mod bootstrap | Replace Script Hook, ASI installation, ReShade and Vulkan interception with explicit registration. Build the editor and its tests separately from the layer. |
| re-input, re-ui, re-overlay | Keyboard/mouse/pad events → editor commands → editor model → ImGui draw lists | Adapt gallery, inspector, timeline, configurable bindings, F1 contextual help, ink cursor, recording indicator and painted menu. Scale for 1080p–4K and 80–125% UI size. Render on the host D3D12 list after scene capture. UI commands operate on IDs and timeline values. |
| re-i18n | Locale and preference → UTF-8 lookup table | Keep all 14 tables, including both Spanish and Chinese variants. Support explicit language choice with English fallback per missing key. |
| re-entities-peds, re-entities-vehicles, re-entities-world, re-camera | Local title state → timestamped snapshots with presence flags | Replace every RDR2 native, layout, capture hook and offset. Title-specific candidates require build identification and independent validation. Model character identity, appearance, bones, vehicle transforms/parts, props, weather, sky, time and camera in editor-owned values. |
| re-recorder, re-audio | Consistent snapshots and final-mix PCM → rolling chunks or manual takes | Default ring covers 60 s subject to byte budget. Shift+F4 pins a snapshot without stopping the ring. F4 starts/stops manual recording, splitting long takes on chunk boundaries. Report retained duration and discontinuities. Keep game and audio clocks correlated across pauses. |
| re-clipfmt, re-projects | Immutable chunks → versioned clips → gallery and project manifests | Own magic, extensions and format version. Validate lengths before allocation. Publish a completed clip with a temporary file and rename. Key gallery thumbnails by clip identity. A project stores ordered clip references, trims, cameras and edits. Preserve missing references for relinking. |
| re-playback | Project time → selected clip, source tick and entity states | Frame steps, scrub, trim, clipboard, undo/redo and 5–200% speed. Seek from a checkpoint, then replay changes in sequence. Source identity includes a generation to survive entity reuse. Preserve live state on entry/exit. Render-only reconstruction needs captured geometry/materials or an equivalent draw source. A color frame alone supports only the recorded viewpoint. |
| re-camera, re-freecam, re-fx | Marker tracks + source poses → view, projection and effect parameters | Game/free/orbit views, cuts, linear/smooth/spline interpolation, attachment and look-at by entity/bone, FOV, speed, DOF, fades, filters and shake including one-shots. F11 selects free flight, drone, walk, follow or lock-on as available. Collision needs a verified query. Restore the previous camera on exit or capability loss. |
| re-export, re-fx, re-audio | Fixed-step scene frames and PCM → media file | Ctrl+Shift+E queues a project render. Sample each shutter interval, accumulate linear-light motion blur, apply DOF with matching depth, LUT, grain, letterbox and color conversion. Add chapter markers. Probe encoders and formats at runtime: H.264/HEVC/AV1 on NVENC/AMF/QSV and ProRes/DNxHR/FFV1/PNG as supported by the build. |
| re-docs, re-build | Distribution, configuration, diagnostic reports | Rewrite install, settings, testing and troubleshooting for this host. Map Shift+F2 marks and Shift+F1 report bundles to editor-owned logs and consented clip files. Preserve upstream copyright and required notices for each reused component. |

### Fidelity limits that affect the design

The reference additionally tracks facial and finger animation, mount tack, sweat and muscle shaders, trains, destructible props, ropes, doors, weapon appearance, speech, footsteps, decals and particle events. Map each to an optional typed track under its entity or world provider. Record the supported-track mask in each clip. A missing sample must remain distinguishable from a zero transform. Final-mix PCM reproduces the captured listener perspective. Repositioned spatial audio requires individual sources. Changes in weather, time, offscreen detail, cutscene views or animation pose require corresponding capture and playback capabilities. Display unavailable operations in the inspector. Preserve unknown optional chunks across lossless project edits.

### Threading, ownership and host contract

The table specifies required semantics, using descriptive operation names. The versioned declarations and actual symbol spelling belong to re-hostapi in include/xiaohu_mod_api.h. re-build copies that header unchanged. Host features are default-off under XIAOHU_MOD_HOST_API. Bootstrap outside loader lock. Negotiate major version, table byte size and capabilities before reading optional trailing fields. Pass fixed-width C scalars, explicit lengths, opaque tokens and caller-owned buffers. Exceptions, Rust panics and allocator ownership stay on their respective sides.

| Operation | Calling context, lifetime and failure behavior |
|---|---|
| Query host, subscribe, unsubscribe | After DLL load, request a compatible table. Missing export or incompatible version leaves the mod idle. Give each subscription a context and handle. Stop delivery and drain outstanding callbacks before freeing context or unloading code. Defer shutdown requested inside a callback. |
| Query session mode and generation | Authoritative local single-player status gates initial capture, every capture batch and publication. Unknown or online status disarms recording, discards uncommitted ring/audio, releases control and invalidates prior generation. Recheck long manual takes and pending writes at commit. |
| Present(frame) | Render-thread callback after game drawing, before Present. Supply device, direct queue, open graphics list, current buffer, extent, format, active swapchain DXGI colour space, resource entry/exit states, generation and frame identifier. Borrow objects during the call. Host closes/submits the list. Mod restores agreed resource states and records copies before drawing menus. Acknowledge submitted work with a host fence/value or equivalent completion token before reusing descriptors or readbacks. |
| Resize, device change and loss | Invalidate frame-dependent views on generation change. Retire resources against completed submissions, skip minimized frames and rebuild format-specific pipelines on the next valid frame. Report HDR color space/transfer separately from pixel format. |
| Input(event) → consumed | Decide synchronously on the input thread using a published capture mask. Copy accepted events to the editor queue. Match key releases to consumed presses, clear held state on focus loss and keep game input active outside editor-owned actions. |
| Pause, set scale, step, release | Serialize control at a simulation boundary. Give control to one owner, preserve prior state, make release idempotent. Step accepts a rational delta and returns an identifier that can be matched to the first rendered frame for that simulation step. Present count alone cannot establish completion. |
| Resolve title RVA, read bytes, write bytes | Restrict to a validated title generation and length, returning status and exact byte count. Sample coherent values at a title-safe point and copy immediately. Writes for camera/poses require an exclusive safe point and a restoration policy. A render-thread callback alone does not establish title-thread exclusion. |
| Audio tap(block) | Mixer thread supplies read-only interleaved PCM or a described layout, sample format, channels, rate, frame count, first sample position and correlated timestamp. Copy into a bounded preallocated queue, release immediately and flag overruns for the consumer. |
| Log(level, UTF-8 span) | Host copies bytes before returning. Bound and rate-limit diagnostics off the audio path. |

**Host API v2 proposal for colour.** The version-negotiated Present payload carries a four-byte unsigned
`color_space` field containing the active DXGI_COLOR_SPACE_TYPE for this frame's swapchain.
Use a separately registered, size-versioned v2 callback. Check the payload size through the field before
reading it. The v1 payload has no size field and cannot be cast to v2. Track the initial DXGI colour space
and successful SetColorSpace1 calls on each swapchain, including recreation and the frame-generation presenter.
Publish DXGI_COLOR_SPACE_CUSTOM when unknown. Pass the reported value to overlay host_frame, export Session::record
and FX Pipeline::convert. Treat a colour-space change as a surface change even when format and extent match.


Session mode, coherent title sampling, frame/step correlation, depth for DOF, color space and GPU completion are integration dependencies. If absent, enable only features whose inputs exist. In particular, a missing session signal blocks recording, and a missing step acknowledgement blocks deterministic export.

### Export sequencing and recovery

The controller resolves project trims, rate changes and camera tracks at rational output time. For frame n, evaluate its shutter substeps in order, request one simulated step, wait for the matching rendered scene, then enqueue GPU accumulation/copy. Ignore duplicate generated presents. Retain staging slots until their fence completes and pause advancement when the encoder queue fills. A worker maps completed rows with the actual pitch and muxes PCM against the same timeline, trimming or resampling at clip boundaries and rate changes. Commit the output only after encoder drain and trailer write. On cancellation, device loss or a failed codec, drain/discard outstanding work safely, close the partial file and restore the clock, camera and input capture. An export is complete only when its requested frames and audio duration have been accounted for.

### Build and verification

Use CMake with the installed MSVC x64 toolchain, a C++17 static core and a shared mod target. Keep the layer header on the narrow adapter target. FFmpeg and optional compression dependencies are pinned by re-build, with binaries, intermediates, package caches and test output on E:. The reference solution and its scripts serve as specifications only. Host-independent smoke tests can drive synthetic snapshots, input, PCM, projects and export timing. Fake-host integration should exercise short API tables, online transition during save, resize with pending GPU work, cancellation, repeated Present and session replacement. Live title fidelity and deterministic rendering require later integration evidence.

## Reference file disposition

The following inventory covers every tracked path at 201910a, including the submodule entry as one dependency. Groups give an action and target subsystem for each path. Keep denotes eligible reusable content subject to its license. Adapt denotes a candidate for porting its behavior or tests. Rewrite includes retiring reference-only integration, assets and tooling where identified. Source reused from upstream retains its original header and records the VIctory adaptation. Consult upstream THIRD_PARTY_NOTICES.md before importing external code, fonts or art.

### Rewrite / local build, packaging, release and configuration

```text
.github/FUNDING.yml
.github/ISSUE_TEMPLATE/bug_report.yml
.github/ISSUE_TEMPLATE/crash_report.yml
.github/workflows/build.yml
.gitignore
.gitmodules
RedemptionEditor.props
RedemptionEditor.sln
RedemptionEditor.user.props.example
RedemptionEditorHost.vcxproj
ReplayClipTool.vcxproj
ReplayCoreTests.vcxproj
ReplayCoreTests.vcxproj.filters
ReplayEditor.vcxproj
ReplayEditor.vcxproj.filters
ReplayEditorLoader.vcxproj
ReplayEditorUiRuntime.vcxproj
ReplayEditorUiTests.vcxproj
ReplayProbe.vcxproj
ReplayProbe.vcxproj.filters
VERSION
dist/RedemptionEditor.ini
tools/audit_retail_only_architecture.py
tools/check_public_build.py
tools/ffmpeg/check_imports.py
tools/ffmpeg/install_ffmpeg.bat
tools/generate_version_header.ps1
tools/i18n/lang_table.py
tools/release/gen_configuration_doc.py
tools/release/package_release.py
```

### Rewrite / local documentation, research references and notices

```text
CONTRIBUTING.md
README.md
THIRD_PARTY_NOTICES.md
docs/architecture.md
docs/building.md
docs/configuration.md
docs/release/ini-and-dev-build.md
docs/release/troubleshooting-keys.md
docs/reporting.md
docs/research/README.md
docs/research/audio-generic-sounds.md
docs/research/audio-listener.md
docs/research/audio-mix-scenes.md
docs/research/audio-speech-params.md
docs/research/audio-voice-volume.md
docs/research/camera-cut.md
docs/research/editor-ui-art.md
docs/research/entities-pools.md
docs/research/entities-sound-query.md
docs/research/export-timer.md
docs/research/footsteps.md
docs/research/fx-fires-decals-effects.md
docs/research/hats-look-and-chain.md
docs/research/horse-tack-mount.md
docs/research/objects-look.md
docs/research/objects-map-owner.md
docs/research/ped-audio-state.md
docs/research/peds-puppets.md
docs/research/peds-weapon-straps.md
docs/research/pose-bind-and-finalizer.md
docs/research/pose-frozen.md
docs/research/recording-capture-probe.md
docs/research/recording-render-targets.md
docs/research/recording-window.md
docs/research/shaders-muscle-vars.md
docs/research/speech-duck-and-slots.md
docs/research/speech-line-request.md
docs/research/vehicles-doors.md
docs/research/vehicles-pieces.md
docs/research/weather-wind-sky-timecycle.md
docs/research/world-drawable-store-crash.md
docs/signatures.md
```

### Keep / license and optional clip compression

```text
LICENSE
external/zstd/LICENSE
external/zstd/README.txt
external/zstd/zstd.c
external/zstd/zstd.h
external/zstd/zstd_errors.h
```

### Rewrite / retire upstream promotional site and RDR2 media

```text
docs/img/banner.jpg
docs/img/h-building.jpg
docs/img/h-contributing.jpg
docs/img/h-credits.jpg
docs/img/h-features.jpg
docs/img/h-how-it-works.jpg
docs/img/h-install.jpg
docs/img/h-layout.jpg
docs/img/h-license.jpg
docs/img/h-limitations.jpg
docs/img/h-privacy.jpg
docs/img/h-screenshots.jpg
docs/img/h-special-thanks.jpg
docs/img/h-support.jpg
docs/img/h-testing.jpg
docs/img/h-translations.jpg
docs/img/h-what-it-is.jpg
docs/img/heartlands.gif
docs/img/ico-clips.png
docs/img/ico-export.png
docs/img/ico-markers.png
docs/img/ico-more.png
docs/img/ico-record.png
docs/img/patreon-cta.jpg
docs/img/rhodes-1.gif
docs/img/shot-desert-ride.jpg
docs/img/shot-rhodes-fight.jpg
docs/img/shot-saint-denis.jpg
docs/img/shot-valentine.jpg
docs/img/timelapse-poster.jpg
docs/img/timelapse.mp4
docs/img/timeline.gif
docs/img/ui-clip-editor-shake.jpg
docs/img/ui-export.jpg
docs/img/ui-free-camera.jpg
docs/img/ui-home-menu.jpg
docs/img/ui-project-editor.jpg
docs/img/ui-recorded-clips.jpg
docs/img/ui-replay-settings.jpg
site/.gitignore
site/assets/SOURCES.txt
site/assets/art-buck.jpg
site/assets/art-buck.webp
site/assets/blur-side-by-side.jpg
site/assets/blur-side-by-side.mp4
site/assets/blur-zoom.jpg
site/assets/blur-zoom.mp4
site/assets/card-dutch.jpg
site/assets/card-dutch.webp
site/assets/card-edit.jpg
site/assets/card-edit.webp
site/assets/card-export.jpg
site/assets/card-export.webp
site/assets/card-record.jpg
site/assets/card-record.webp
site/assets/export-presets.jpg
site/assets/export-presets.mp4
site/assets/hero-letterbox.jpg
site/assets/hero-letterbox.mp4
site/assets/nexusmods.svg
site/assets/rdr2-hero-m.jpg
site/assets/rdr2-hero-m.webp
site/assets/rdr2-hero.jpg
site/assets/rdr2-hero.webp
site/assets/shutter-angle.jpg
site/assets/shutter-angle.mp4
site/assets/stars.jpg
site/assets/stars.webp
site/assets/still-wagon.jpg
site/assets/still-wagon.webp
site/assets/tex-red.jpg
site/assets/tex-red.webp
site/assets/torn-edge.png
site/assets/torn-frame.png
site/index.html
site/vercel.json
```

### Adapt / editor UI and input model

```text
editor/bundled_files.h
editor/clip_thumbnails.h
editor/display_font.h
editor/qa_shots.h
editor/readback_release.h
editor/rec_indicator_window.h
editor/replay_editor_addon.cpp
editor/replay_editor_addon_export.cpp
editor/replay_editor_addon_help.cpp
editor/replay_editor_addon_internal.h
editor/replay_editor_addon_markers.cpp
editor/replay_editor_addon_menus.cpp
editor/replay_editor_addon_projects.cpp
editor/replay_editor_addon_timeline.cpp
editor/seek_freeze.h
editor/ui_art.h
editor/ui_probe.h
src/camera_overlay.cpp
src/camera_overlay.h
src/camera_overlay_channel.h
src/editor_bridge.cpp
src/editor_bridge.h
src/editor_cursor.h
src/editor_input.h
src/editor_keys.h
src/editor_keys_ini.h
src/editor_protocol.h
src/editor_ui_qa.h
src/i18n.h
src/rec_indicator.h
src/ui_layout_check.h
src/ui_scale.h
```

### Rewrite / host bootstrap, renderer and input, retire reference loader and interception dependencies

```text
editor/editor_loader.cpp
external/reshade
host/RedemptionEditorHost.def
host/RedemptionEditorHost.json
host/d3d12/d3d12_asi_install.h
host/d3d12/d3d12_backend.cpp
host/d3d12/d3d12_backend.h
host/d3d12/d3d12_hooks.cpp
host/d3d12/d3d12_hooks.h
host/d3d12/shims/dll_log.hpp
host/d3d12/shims/dll_resources.hpp
host/d3d12/shims/hook_manager.hpp
host/d3d12/shims/utf8/unchecked.h
host/host_backend.h
host/host_core_loader.cpp
host/host_core_loader.h
host/host_imgui_renderer.cpp
host/host_imgui_renderer.h
host/host_imgui_table.cpp
host/host_input.cpp
host/host_input.h
host/host_input_imgui.cpp
host/host_log.cpp
host/host_log.h
host/host_main.cpp
host/host_owner.h
host/host_runtime.cpp
host/host_runtime.h
host/input_rules.h
host/shims/dll_log.hpp
host/shims/glad/vulkan.h
host/third_party/directx-headers/LICENSE.txt
host/third_party/directx-headers/README.txt
host/third_party/directx-headers/include/d3d12.h
host/third_party/directx-headers/include/d3d12sdklayers.h
host/third_party/directx-headers/include/d3dcommon.h
host/third_party/directx-headers/include/dxgicommon.h
host/third_party/directx-headers/include/dxgiformat.h
host/third_party/glad/LICENSE.txt
host/third_party/glad/include/glad/vulkan.h
host/third_party/glad/include/vk_platform.h
host/third_party/glad/src/vulkan.c
host/third_party/vma/LICENSE.txt
host/third_party/vma/vk_mem_alloc.h
host/vk/imgui_spirv.h
host/vk/vk_layer.cpp
main.cpp
script.cpp
script.h
script_internal.h
```

### Adapt / UI artwork and font, verify redistribution or replace

```text
editor/fonts/Redemption.otf
editor/ui/bar_red.png
editor/ui/bar_torn.png
editor/ui/brush_red.png
editor/ui/corner_star.png
editor/ui/cursor_ink.png
editor/ui/divider.png
editor/ui/edge_ink.png
editor/ui/edge_torn.png
editor/ui/icon_cut.png
editor/ui/icon_cut_selected.png
editor/ui/icon_key.png
editor/ui/icon_key_selected.png
editor/ui/icon_key_tick.png
editor/ui/icon_playhead.png
editor/ui/icon_seam.png
editor/ui/icon_shake.png
editor/ui/icon_shake_selected.png
editor/ui/icon_trim_in.png
editor/ui/icon_trim_out.png
editor/ui/loading_cylinder.png
editor/ui/menu_clips.png
editor/ui/menu_clips_white.png
editor/ui/menu_close_project.png
editor/ui/menu_close_project_white.png
editor/ui/menu_edit_clip.png
editor/ui/menu_edit_clip_white.png
editor/ui/menu_edit_project.png
editor/ui/menu_edit_project_white.png
editor/ui/menu_export.png
editor/ui/menu_export_white.png
editor/ui/menu_new_project.png
editor/ui/menu_new_project_white.png
editor/ui/menu_projects.png
editor/ui/menu_projects_white.png
editor/ui/menu_record.png
editor/ui/menu_record_white.png
editor/ui/menu_save_buffer.png
editor/ui/menu_save_buffer_white.png
editor/ui/menu_settings.png
editor/ui/menu_settings_white.png
editor/ui/panel_grain.png
editor/ui/reel_mark.png
editor/ui/row_box.png
editor/ui/row_ink.png
editor/ui/tool_camera.png
editor/ui/tool_camera_white.png
editor/ui/tool_dof.png
editor/ui/tool_dof_white.png
editor/ui/tool_effects.png
editor/ui/tool_effects_white.png
editor/ui/tool_shake.png
editor/ui/tool_shake_white.png
editor/ui/tool_weather.png
editor/ui/tool_weather_white.png
```

### Keep / localized resources

```text
editor/lang/de.lang
editor/lang/en.lang
editor/lang/es-MX.lang
editor/lang/es.lang
editor/lang/fr.lang
editor/lang/it.lang
editor/lang/ja.lang
editor/lang/ko.lang
editor/lang/pl.lang
editor/lang/pt-BR.lang
editor/lang/ru.lang
editor/lang/tr.lang
editor/lang/zh-CN.lang
editor/lang/zh-TW.lang
```

### Rewrite / D3D12 export and host audio adapter, retire foreign backends

```text
editor/render_export/audio_loopback.cpp
editor/render_export/gpu_export.cpp
editor/render_export/gpu_export.h
editor/render_export/reshade_query_abi.h
editor/render_export/shaders/export_convert_spirv.h
```

### Adapt / export controller, encoder and verification

```text
editor/render_export/audio_sink.h
editor/render_export/convert_ref.h
editor/render_export/encoder_select.h
editor/render_export/encoder_sink.cpp
editor/render_export/encoder_sink.h
editor/render_export/export_controller.h
editor/render_export/export_finish.h
editor/render_export/export_memory.cpp
editor/render_export/export_memory.h
editor/render_export/export_segments.h
editor/render_export/export_types.h
editor/render_export/ffmpeg_args.h
editor/render_export/libav_encoder.cpp
editor/render_export/libav_encoder.h
editor/render_export/project_parts.h
editor/render_export/readback_ring.h
editor/render_export/render_export.cpp
editor/render_export/shaders/export_convert.hlsl
editor/render_export/shaders/export_convert_dxil.h
src/export_audio_mute.cpp
src/export_audio_mute.h
src/export_channel.h
src/export_hold.h
src/export_probe.cpp
src/export_probe.h
src/export_schedule.h
src/export_timer.cpp
src/export_timer.h
src/project_export_plan.h
```

### Adapt / FFmpeg dependency configuration

```text
external/ffmpeg/triplets/x64-windows-release.cmake
external/ffmpeg/vcpkg.json
```

### Rewrite / runtime support and title adapter, retain relevant behavior as fixtures

```text
src/anim_lod_hook.cpp
src/anim_lod_hook.h
src/anim_visible.h
src/animal_bank.h
src/appearance_track.h
src/buffer_coverage.h
src/burn_level.cpp
src/burn_level.h
src/capture_capacity.h
src/category_state.cpp
src/category_state.h
src/category_state_core.h
src/deferred_log.h
src/engine_calls.cpp
src/engine_calls.h
src/engine_hud.cpp
src/engine_hud.h
src/engine_sigs.h
src/entity_appearance.cpp
src/entity_appearance.h
src/entity_cache.cpp
src/entity_cache.h
src/entity_discovery.h
src/entity_events.cpp
src/entity_events.h
src/entity_lifecycle.cpp
src/entity_lifecycle.h
src/entity_pools.cpp
src/entity_pools.h
src/entity_query.h
src/entity_query_hook.cpp
src/entity_query_track.h
src/entity_selection.cpp
src/entity_selection.h
src/entity_transform.cpp
src/entity_transform.h
src/env_override.h
src/environment_track.h
src/event_ring.h
src/finalizer_owner.h
src/foot_event_core.h
src/foot_material.h
src/foot_movement_core.h
src/frag_observer.cpp
src/frag_observer.h
src/frag_piece.h
src/game_sig.cpp
src/game_sig.h
src/game_sig_core.h
src/game_sig_site.h
src/guarded_memory.h
src/hook_batch.h
src/host_layer_env.h
src/ini_public.h
src/ipl_candidates.h
src/mod_clock.h
src/mod_identity.h
src/model_names.h
src/model_names_table.inl
src/module_lifetime.h
src/muscle_watch.h
src/no_record_fallback.h
src/pause_spans.h
src/playback_cache.h
src/player_hold.h
src/prefix_hold.h
src/readable_page.h
src/region_cache.h
src/reins_guard.cpp
src/reins_guard.h
src/render_target.cpp
src/render_target.h
src/render_target_core.h
src/replay_capture.cpp
src/replay_capture.h
src/replay_capture_internal.h
src/replay_capture_sampling.cpp
src/replay_context.h
src/replay_events.cpp
src/replay_events.h
src/replay_events_blood_gore.cpp
src/replay_events_fx.cpp
src/replay_events_internal.h
src/replay_events_playback.cpp
src/replay_playback.cpp
src/replay_playback.h
src/replay_playback_advance.cpp
src/replay_playback_internal.h
src/replay_playback_look.cpp
src/replay_playback_watch.cpp
src/script_config.cpp
src/script_editor.cpp
src/script_free_cam.cpp
src/script_recording.cpp
src/script_theatre.cpp
src/script_transport.cpp
src/seek_settle.h
src/segment_switch.h
src/session_reset.h
src/sha256.h
src/theatre_exit.h
src/thread_names.h
src/trusted_regions.h
src/vegetation_speed.cpp
src/vegetation_speed.h
src/version.rc
src/zone_names.h
```

### Rewrite / host PCM and optional title audio-event tracks

```text
src/audio_observer.cpp
src/audio_observer.h
src/audio_observer_foot.cpp
src/audio_observer_generic.cpp
src/audio_observer_internal.h
src/audio_observer_ped.cpp
src/audio_observer_sounds.cpp
src/audio_observer_speech.cpp
src/entity_sound_tally.h
src/game_listener.cpp
src/game_listener.h
src/game_listener_core.h
src/horse_audio_evidence.cpp
src/horse_audio_evidence.h
src/horse_audio_session.h
src/horse_sound_report.h
src/melee_sound_check.h
src/mix_probe.cpp
src/mix_probe.h
src/mix_probe_core.h
src/mix_scene.cpp
src/mix_scene.h
src/mix_scene_core.h
src/mix_scene_pool_core.h
src/mount_audio.h
src/music_stop.h
src/ped_audio_state.cpp
src/ped_audio_state.h
src/puppet_audio_rule.h
src/replay_events_ped_audio.cpp
src/replay_events_sounds.cpp
src/replay_events_speech.cpp
src/replay_events_speech_record.cpp
src/shot_audio_delay.h
src/sound_capture.cpp
src/sound_capture.h
src/sound_census.cpp
src/sound_census.h
src/sound_census_core.h
src/sound_check_core.h
src/sound_generic.cpp
src/sound_generic.h
src/sound_generic_core.h
src/sound_generic_player.cpp
src/sound_generic_player_core.h
src/sound_owner_table.h
src/sound_slot_policy.h
src/sound_world_core.h
src/soundfx_probe.cpp
src/soundfx_probe.h
src/soundfx_probe_core.h
src/speech_conversation.h
src/speech_duck.cpp
src/speech_duck.h
src/speech_duck_core.h
src/speech_identity.h
src/speech_level_core.h
src/speech_level_probe.cpp
src/speech_level_probe.h
src/speech_player_route.h
src/speech_record_match.h
src/speech_replay_rules.h
src/speech_request.h
src/speech_resume.h
src/speech_script_path.h
src/speech_slots.h
src/vehicle_sound_rule.h
src/volume_probe.cpp
src/volume_probe.h
src/volume_probe_core.h
src/world_sound_probe.cpp
src/world_sound_probe.h
```

### Rewrite / target diagnostics and developer instrumentation

```text
src/bench_paths.h
src/bench_script.cpp
src/bench_script.h
src/bench_shot.h
src/capture_probe.cpp
src/capture_probe.h
src/capture_probe_core.h
src/crash_dump_copy.h
src/crash_evidence_rules.h
src/crash_notice.h
src/drawstore_probe.cpp
src/drawstore_probe.h
src/drawstore_probe_core.h
src/log_format.h
src/log_policy.h
src/profiler.cpp
src/profiler.h
src/qa_bundle.cpp
src/qa_bundle.h
src/qa_health.h
src/qa_image.h
src/qa_jpeg.h
src/qa_kit.cpp
src/qa_kit.h
src/qa_marks.h
src/qa_report.h
src/qa_shared.h
src/qa_zip.h
src/replay_bench.cpp
src/replay_bench.h
src/replay_bench_execute.cpp
src/replay_bench_internal.h
src/reshade_check.h
```

### Adapt / geometry, marker evaluation and transport, replace title access

```text
src/camera_bones.h
src/camera_cut.h
src/camera_effects.cpp
src/camera_effects.h
src/camera_marker_shake.cpp
src/camera_marker_shake.h
src/camera_shake.cpp
src/camera_shake.h
src/camera_shake_custom.cpp
src/camera_shake_custom.h
src/camera_spline.cpp
src/camera_spline.h
src/camera_track.cpp
src/camera_track.h
src/camera_track_internal.h
src/camera_track_markers.cpp
src/camera_track_spline.cpp
src/free_cam.cpp
src/free_cam.h
src/playback_time.h
src/pose_deadband_smooth.cpp
src/pose_deadband_smooth.h
src/pose_math.cpp
src/pose_math.h
src/replay_markers.cpp
src/replay_markers.h
src/replay_transport.cpp
src/replay_transport.h
src/time_scale.h
```

### Adapt / storage, projects and clip catalog

```text
src/clip_area.h
src/clip_compress.cpp
src/clip_compress.h
src/clip_compress_worker.cpp
src/clip_compress_worker.h
src/clip_file.cpp
src/clip_file.h
src/clip_file_events.cpp
src/clip_file_internal.h
src/clip_file_sounds.cpp
src/clip_file_world.cpp
src/clip_load_wait.h
src/clip_pack.cpp
src/clip_pack.h
src/clip_pointer_audit.h
src/clip_save_queue.h
src/clip_sites.h
src/clip_start_gate.h
src/project_name.h
src/replay_project.cpp
src/replay_project.h
src/storage_paths.h
src/track_index.h
```

### Rewrite / world, props and visual tracks

```text
src/decal_add_guard.h
src/decal_observer.cpp
src/decal_observer.h
src/decal_producer_gate.h
src/decal_state.h
src/door_rebind.h
src/door_table.h
src/fire_initial.h
src/fire_observer.cpp
src/fire_observer.h
src/fx_check_core.h
src/fx_motion_rule.h
src/fx_observer.cpp
src/fx_observer.h
src/moon_track.h
src/object_check.h
src/object_look.cpp
src/object_look.h
src/object_look_core.h
src/registered_fx_rule.h
src/replay_doors.cpp
src/replay_doors.h
src/replay_events_decals.cpp
src/replay_events_fire.cpp
src/replay_events_fx_registered.cpp
src/replay_objects.cpp
src/replay_objects.h
src/replay_objects_internal.h
src/replay_objects_playback.cpp
src/replay_objects_record_parts.cpp
src/replay_objects_recording.cpp
src/replay_objects_recording_internal.h
src/replay_objects_recording_world.cpp
src/replay_objects_stands.cpp
src/replay_playback_world.cpp
src/replay_ropes.cpp
src/replay_ropes.h
src/replay_world.cpp
src/replay_world.h
src/rope_models.h
src/rope_observer.cpp
src/rope_observer.h
src/rope_track.cpp
src/rope_track.h
src/rope_world.h
src/script_clip_world.cpp
src/script_fx_loop.h
src/shader_vars_core.h
src/shader_vars_hook.cpp
src/shader_vars_hook.h
src/shader_vars_replay.cpp
src/shader_vars_replay.h
src/shot_fx_audit_core.h
src/sky_state.cpp
src/sky_state.h
src/sky_track.h
src/sun_control.cpp
src/sun_control.h
src/timecycle_state.cpp
src/timecycle_state.h
src/timecycle_track.h
src/weather_state.cpp
src/weather_state.h
src/wind_replay.cpp
src/wind_replay.h
src/wind_replay_core.h
src/world_focus_core.h
src/world_landing.h
src/world_model.h
src/world_notice.h
src/world_state.h
src/world_theatre.h
src/world_theatre_engine.cpp
src/world_theatre_engine.h
```

### Rewrite / character capture, appearance and pose playback

```text
src/frozen_pose_check.h
src/hat_chain.h
src/hat_look.h
src/metaped_reader.cpp
src/metaped_reader.h
src/metaped_state.h
src/mount_placement.cpp
src/mount_placement.h
src/mount_placement_core.cpp
src/object_pose.h
src/ped_blood.cpp
src/ped_blood.h
src/ped_gore.cpp
src/ped_gore.h
src/ped_speed_core.h
src/player_weapon_bank_core.h
src/pose_capture.cpp
src/pose_capture.h
src/pose_capture_internal.h
src/pose_capture_override.cpp
src/pose_capture_recording.cpp
src/pose_capture_rules.h
src/pose_capture_worker.cpp
src/pose_fidelity.cpp
src/pose_fidelity.h
src/pose_fidelity_core.cpp
src/pose_hash.h
src/pose_jerk.cpp
src/pose_jerk.h
src/pose_playback.cpp
src/pose_playback.h
src/pose_rate_check.h
src/pose_segments.cpp
src/pose_segments.h
src/pose_skeleton_fields.h
src/pose_skeleton_layout.cpp
src/pose_skeleton_layout.h
src/pose_stream.cpp
src/pose_stream.h
src/puppet_blink.h
src/puppet_collision.cpp
src/puppet_collision.h
src/puppet_lod.h
src/puppet_watch.h
src/replay_events_weapons.cpp
src/replay_objects_weapon_play.cpp
src/replay_playback_puppets.cpp
src/replay_puppets.h
src/skeleton_map.h
src/skeleton_resolve.cpp
src/skeleton_resolve.h
src/skeleton_signature.h
src/skeleton_walk.h
src/still_pose_core.h
src/strap_state_core.h
src/tpose_check.h
src/weapon_bones_core.h
src/weapon_components.h
src/weapon_fx_intent_core.h
src/weapon_look_core.h
src/weapon_observer.cpp
src/weapon_observer.h
src/weapon_order_core.h
```

### Adapt / recorder and memory accounting

```text
src/record_gate.h
src/recording_window.cpp
src/recording_window.h
src/replay_buffer.h
src/replay_recorder.h
src/replay_recording.h
src/state_budget.h
```

### Rewrite / vehicle capture and playback

```text
src/replay_trains.cpp
src/replay_trains.h
src/train_consist.h
src/vehicle_doors.h
src/vehicle_doors_engine.cpp
src/vehicle_doors_engine.h
src/vehicle_pieces.h
```

### Rewrite / title camera and free-camera control

```text
src/script_camera.cpp
```

### Adapt / synthetic core, format and UI verification, replace RDR2 fixtures

```text
tests/appearance_tests.cpp
tests/bench_script_tests.cpp
tests/camera2_tests.cpp
tests/camera_attach_tests.cpp
tests/camera_cine_tests.cpp
tests/camera_custom_tests.cpp
tests/camera_fx_tests.cpp
tests/camera_marker_shake_tests.cpp
tests/camera_marker_tests.cpp
tests/camera_spline_tests.cpp
tests/camera_track_tests.cpp
tests/capture_probe_tests.cpp
tests/category_state_tests.cpp
tests/clip_file_tests.cpp
tests/crash_evidence_tests.cpp
tests/decal_add_guard_tests.cpp
tests/decal_gate_tests.cpp
tests/drawstore_probe_tests.cpp
tests/dynamite_fuse_tests.cpp
tests/editor_cursor_tests.cpp
tests/editor_input_tests.cpp
tests/editor_keys_tests.cpp
tests/editor_ui_qa_tests.cpp
tests/entity_cache_tests.cpp
tests/entity_lifecycle_tests.cpp
tests/entity_pools_tests.cpp
tests/env_override_tests.cpp
tests/event_ring_tests.cpp
tests/export_hold_tests.cpp
tests/export_memory_tests.cpp
tests/export_schedule_tests.cpp
tests/export_segments_tests.cpp
tests/foot_event_tests.cpp
tests/foot_material_tests.cpp
tests/foot_movement_tests.cpp
tests/frozen_pose_tests.cpp
tests/fx_check_tests.cpp
tests/fx_residue_tests.cpp
tests/gallop_tests.cpp
tests/game_listener_tests.cpp
tests/game_sig_site_tests.cpp
tests/game_sig_tests.cpp
tests/horse_audio_evidence_tests.cpp
tests/horse_sound_gaps_tests.cpp
tests/host_input_tests.cpp
tests/i18n_tests.cpp
tests/ini_public_tests.cpp
tests/jitter_tests.cpp
tests/lifecycle_tests.cpp
tests/lod_doors_camera_tests.cpp
tests/loot_objects_tests.cpp
tests/loot_tests.cpp
tests/map_data_tests.cpp
tests/missing_sound_tests.cpp
tests/mix_probe_tests.cpp
tests/mod_hygiene_tests.cpp
tests/model_names_tests.cpp
tests/mount_placement_tests.cpp
tests/muscle_watch_tests.cpp
tests/music_stop_tests.cpp
tests/object_check_tests.cpp
tests/object_look_tests.cpp
tests/old_camera_payload.h
tests/particle_replay_tests.cpp
tests/pause_spans_tests.cpp
tests/ped_speed_tests.cpp
tests/playback_perf_tests.cpp
tests/player_hold_tests.cpp
tests/player_weapon_bank_tests.cpp
tests/pose_capture_rules_tests.cpp
tests/pose_capture_tests.cpp
tests/pose_fidelity_tests.cpp
tests/pose_jerk_tests.cpp
tests/pose_rate_tests.cpp
tests/pose_sample_tests.cpp
tests/pose_segments_tests.cpp
tests/pose_stream_tests.cpp
tests/profiler_tests.cpp
tests/project_export_tests.cpp
tests/project_tests.cpp
tests/puppet_blink_tests.cpp
tests/puppet_sounds_tests.cpp
tests/puppet_watch_tests.cpp
tests/qa_kit_tests.cpp
tests/rec_indicator_tests.cpp
tests/record_gate_tests.cpp
tests/recording_window_tests.cpp
tests/render_target_tests.cpp
tests/replay_fix_tests.cpp
tests/replay_transport_tests.cpp
tests/retail_core_tests.cpp
tests/rope_track_tests.cpp
tests/saddle_skid_sound_tests.cpp
tests/scenery_speech_tests.cpp
tests/seek_settle_tests.cpp
tests/session_reset_tests.cpp
tests/shader_vars_tests.cpp
tests/skeleton_map_horses_029.h
tests/skeleton_map_tests.cpp
tests/skeleton_signature_tests.cpp
tests/skid_hoof_sound_tests.cpp
tests/sky_track_tests.cpp
tests/sound_census_tests.cpp
tests/sound_check_036_tests.cpp
tests/sound_check_tests.cpp
tests/sound_generic_player_tests.cpp
tests/sound_generic_tests.cpp
tests/sound_particles_tests.cpp
tests/sound_slot_policy_tests.cpp
tests/sound_world_tests.cpp
tests/soundfx_probe_tests.cpp
tests/spawned_props_tests.cpp
tests/speech_conversation_tests.cpp
tests/speech_prompt_ghost_tests.cpp
tests/speech_seek_tests.cpp
tests/speech_slots_tests.cpp
tests/speech_tests.cpp
tests/still_pose_tests.cpp
tests/stop_path_tests.cpp
tests/storage_paths_tests.cpp
tests/strap_state_tests.cpp
tests/theatre_exit_tests.cpp
tests/theatre_tests.cpp
tests/time_scale_tests.cpp
tests/train_consist_tests.cpp
tests/train_replay_tests.cpp
tests/ui_layout_tests.cpp
tests/ui_scale_tests.cpp
tests/vehicle_pieces_tests.cpp
tests/vehicle_sound_tests.cpp
tests/voices_tests.cpp
tests/volume_probe_tests.cpp
tests/weapon_bones_tests.cpp
tests/weapon_butt_tests.cpp
tests/weapon_look_tests.cpp
tests/weapon_order_tests.cpp
tests/wind_replay_tests.cpp
tests/world_cleanup_tests.cpp
tests/world_focus_tests.cpp
tests/world_model_tests.cpp
tests/world_recording_tests.cpp
tests/world_state_tests.cpp
tools/clip_tool/clip_tool.cpp
tools/tests/test_audit_retail_only_architecture.py
tools/ui_harness/fake_runtime.h
tools/ui_harness/gen_fake_runtime.py
tools/ui_harness/ui_harness.h
tools/ui_harness/ui_harness_export_stub.cpp
tools/ui_harness/ui_harness_fixtures.inl
tools/ui_harness/ui_harness_main.cpp
tools/ui_harness/ui_harness_runtime.cpp
tools/ui_harness/ui_harness_runtime.h
```
