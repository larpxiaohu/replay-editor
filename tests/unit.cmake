# Run the offline suites with: cmake --build <build-dir> --target replay_unit_tests
function(replay_unit name test_source)
    cmake_parse_arguments(TEST "" "" "ARGS" ${ARGN})
    add_executable(${name} tests/${test_source} ${TEST_UNPARSED_ARGUMENTS})
    target_include_directories(${name} PRIVATE include src)
    target_compile_features(${name} PRIVATE cxx_std_17)
    target_compile_definitions(${name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    # Several fixtures use assert for both exercising and checking operations.
    target_compile_options(${name} PRIVATE
        "$<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG;/utf-8>"
        "$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-UNDEBUG>")
    add_test(NAME ${name} COMMAND ${name} ${TEST_ARGS})
    set_tests_properties(${name} PROPERTIES LABELS replay_unit)
    set_property(GLOBAL APPEND PROPERTY replay_unit_targets ${name})
endfunction()

replay_unit(dolly_test dolly_test.cpp src/freecam/free_cam.cpp)
replay_unit(preset_test preset_test.cpp src/fx/cube.cpp)
replay_unit(scene_pose_test scene_pose_test.cpp src/recorder/entity_tracks.cpp)
replay_unit(movement_test movement_test.cpp src/recorder/entity_tracks.cpp)
replay_unit(v4_scene_test v4_scene_test.cpp src/recorder/entity_tracks.cpp src/scene/v4_scene_host.cpp src/clip_format.cpp)
replay_unit(director_test director_test.cpp src/director/director.cpp src/director/director_anims.cpp src/director/director_runtime.cpp src/director/props.cpp src/recorder/entity_tracks.cpp src/scene/v4_scene_host.cpp src/clip_format.cpp)
replay_unit(v4_pose_test v4_pose_test.cpp src/recorder/entity_tracks.cpp src/scene/v4_scene_host.cpp src/clip_format.cpp src/playback/markers.cpp src/freecam/free_cam.cpp)
replay_unit(scene_freeze_fake scene_freeze_fake.cpp)
replay_unit(audio_test audio_test.cpp src/audio/audio.cpp src/audio/audio_host.cpp src/recorder/recorder.cpp)
replay_unit(controller_load controller_load.cpp ARGS "$<TARGET_FILE:ReplayEditor>")
add_dependencies(controller_load ReplayEditor)
replay_unit(settings_test settings_test.cpp src/settings.cpp)
replay_unit(first_run_test first_run_test.cpp src/ui/first_run.cpp src/settings.cpp)
foreach(fault present-cpp input-seh worker-seh audio-seh)
    add_test(NAME controller_fault_${fault} COMMAND controller_load "$<TARGET_FILE:ReplayEditor>" ${fault})
    set_tests_properties(controller_fault_${fault} PROPERTIES LABELS replay_unit TIMEOUT 15)
endforeach()
set(controller_sources src/controller/controller.cpp src/controller/first_use.cpp src/controller/project_play.cpp src/controller/director_controller.cpp src/controller/director_anims_controller.cpp src/controller/frozen_camera.cpp src/controller/picture_look.cpp src/fx/look_pass.cpp src/controller/frozen_shot.cpp src/director/director.cpp src/director/director_anims.cpp src/director/director_runtime.cpp src/director/props.cpp src/scene/v4_scene_host.cpp src/export/audio_mix.cpp src/ui/project_audio.cpp src/clip_format.cpp src/playback/markers.cpp src/picture/format.cpp src/picture/track.cpp src/picture/codec.cpp src/settings.cpp src/controller/editing.cpp src/projects.cpp src/gallery.cpp src/movies.cpp src/stills.cpp src/recorder/entity_tracks.cpp
    src/controller/export_worker.cpp src/export/session.cpp src/export/capture.cpp src/input/hotkeys.cpp
    src/input/editor_input.cpp src/input/host_input.cpp src/input/gamepad_navigation.cpp src/ui/editor_ui.cpp src/ui/first_run.cpp src/ui/director_anim_panel.cpp src/ui/director_props.cpp src/freecam/free_cam.cpp
    src/audio/audio.cpp src/audio/audio_host.cpp src/audio/decoder.cpp src/audio/mixer.cpp src/audio/beats.cpp src/audio/preview.cpp src/recorder/recorder.cpp)
replay_unit(controller_test controller_test.cpp ${controller_sources})
replay_picture_codec(controller_test)
replay_unit(controller_edit controller_edit.cpp ${controller_sources})
replay_picture_codec(controller_edit)
target_link_libraries(controller_edit PRIVATE replay_overlay windowscodecs ole32 shell32)
target_link_libraries(controller_test PRIVATE replay_overlay windowscodecs ole32 shell32)
add_test(NAME controller_legacy COMMAND controller_test legacy)
add_test(NAME controller_script COMMAND controller_test script)
add_test(NAME controller_script_verbs COMMAND controller_test script-verbs)
add_test(NAME controller_script_verbs2 COMMAND controller_test script-verbs2)
add_test(NAME controller_script_file COMMAND controller_test script-file)
add_test(NAME controller_title_view COMMAND controller_test title)
add_test(NAME controller_camera_only COMMAND controller_test camera-only)
set_tests_properties(controller_legacy controller_script controller_script_verbs controller_script_verbs2 controller_script_file controller_title_view controller_camera_only PROPERTIES LABELS replay_unit)

replay_unit(recorder_test recorder_test.cpp src/recorder/recorder.cpp)
replay_unit(entity_tracks_test entity_tracks_test.cpp src/recorder/entity_tracks.cpp src/recorder/reader_track_source.cpp
    src/recorder/recorder.cpp src/recorder/snapshot_file_sink.cpp src/clip_format.cpp
    src/entities/ped_reader.cpp src/entities/vehicle_reader.cpp src/world/world_reader.cpp
    ARGS "${CMAKE_CURRENT_BINARY_DIR}/entity-tracks.vclip")
replay_unit(snapshot_file_test snapshot_file_test.cpp src/recorder/snapshot_file_sink.cpp src/clip_format.cpp)
# Rolling record, long takes, loads, crashes, short memory, slow drives.
set(recording_sources src/recorder/recorder.cpp src/recorder/scene_history.cpp src/recorder/take.cpp
    src/recorder/entity_tracks.cpp src/scene/v4_scene_host.cpp src/clip_format.cpp src/gallery.cpp
    src/audio/audio.cpp src/picture/track.cpp src/picture/format.cpp src/picture/codec.cpp src/export/capture.cpp)
replay_unit(recording_test recording_test.cpp ${recording_sources})
target_include_directories(recording_test PRIVATE bench)
target_link_libraries(recording_test PRIVATE d3d12 dxgi dxguid)
set_tests_properties(recording_test PROPERTIES TIMEOUT 240)
add_executable(recording_bench bench/recording_load.cpp ${recording_sources})
target_include_directories(recording_bench PRIVATE include src bench)
target_compile_features(recording_bench PRIVATE cxx_std_17)
target_compile_definitions(recording_bench PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(recording_bench PRIVATE d3d12 dxgi dxguid psapi)
replay_unit(input_routing input_routing.cpp)
replay_unit(picture_warp picture_warp.cpp src/clip_format.cpp src/picture/format.cpp src/picture/track.cpp src/picture/codec.cpp src/export/capture.cpp)
replay_picture_codec(picture_warp)
add_test(NAME picture_highres COMMAND picture_warp highres)
set_tests_properties(picture_highres PROPERTIES LABELS replay_unit TIMEOUT 60)
if(NOT REPLAY_PICTURE_AV_INCLUDE)
    add_test(NAME picture_no_encoder COMMAND picture_warp no-encoder)
    set_tests_properties(picture_no_encoder PROPERTIES LABELS replay_unit)
endif()
replay_unit(picture_codec_test picture_codec.cpp src/picture/format.cpp src/picture/track.cpp
    src/picture/codec.cpp src/export/capture.cpp ARGS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/red-idr.h264")
replay_picture_codec(picture_codec_test)
target_link_libraries(picture_codec_test PRIVATE dxgi d3d12 dxguid)
target_link_libraries(picture_warp PRIVATE dxgi d3d12 dxguid)
if(REPLAY_PICTURE_AV_INCLUDE AND REPLAY_FFMPEG_DIR AND encoder_dlls)
    add_custom_command(TARGET picture_codec_test POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:picture_codec_test>/ReplayEditor/ffmpeg"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${encoder_dlls}
                "$<TARGET_FILE_DIR:picture_codec_test>/ReplayEditor/ffmpeg" VERBATIM)
    add_test(NAME picture_codec_runtime COMMAND picture_codec_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/red-idr.h264" runtime)
    set_tests_properties(picture_codec_runtime PROPERTIES LABELS replay_unit)
endif()
replay_unit(clip_inspect clip_inspect.cpp src/clip_format.cpp src/audio/audio.cpp src/picture/format.cpp
    src/picture/track.cpp src/picture/codec.cpp src/export/capture.cpp ARGS --self-test)
add_test(NAME clip_inspect_gaps COMMAND clip_inspect --self-test-gaps)
set_tests_properties(clip_inspect_gaps PROPERTIES LABELS replay_unit)
replay_picture_codec(clip_inspect)
target_link_libraries(clip_inspect PRIVATE dxgi d3d12 dxguid windowscodecs ole32)
if(REPLAY_PICTURE_AV_INCLUDE AND REPLAY_FFMPEG_DIR AND encoder_dlls)
    add_custom_command(TARGET clip_inspect POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:clip_inspect>/ReplayEditor/ffmpeg"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${encoder_dlls}
                "$<TARGET_FILE_DIR:clip_inspect>/ReplayEditor/ffmpeg" VERBATIM)
endif()
replay_unit(playback_frame_clip playback_frame_clip.cpp)
replay_unit(shot_list_test shot_list_test.cpp src/clip_format.cpp)
replay_unit(marker_format_test marker_format_test.cpp src/clip_format.cpp)
replay_unit(timeline_seek_test timeline_seek_test.cpp src/projects.cpp src/clip_format.cpp src/ui/editor_ui.cpp src/ui/first_run.cpp src/ui/director_anim_panel.cpp src/ui/director_props.cpp src/director/props.cpp src/freecam/free_cam.cpp src/ui/project_audio.cpp src/settings.cpp)
target_link_libraries(timeline_seek_test PRIVATE replay_overlay)
replay_unit(film_project_test film_project_test.cpp src/audio/beats.cpp src/clip_format.cpp src/playback/markers.cpp src/freecam/free_cam.cpp src/audio/audio.cpp)
replay_unit(projects_tests projects_tests.cpp src/projects.cpp src/gallery.cpp src/clip_format.cpp)
set(replay_input_sources src/input/editor_input.cpp src/input/host_input.cpp src/input/gamepad_navigation.cpp)
add_executable(hotkey_tests tests/hotkeys.cpp src/input/hotkeys.cpp ${replay_input_sources})
target_include_directories(hotkey_tests PRIVATE include)
target_link_libraries(hotkey_tests PRIVATE replay_overlay)
add_test(NAME hotkeys COMMAND hotkey_tests)
set_tests_properties(hotkeys PROPERTIES LABELS replay_unit)
set_property(GLOBAL APPEND PROPERTY replay_unit_targets hotkey_tests)
replay_unit(host_input host_input.cpp ${replay_input_sources})
replay_unit(gamepad_navigation gamepad_navigation.cpp ${replay_input_sources} src/ui/editor_ui.cpp src/ui/first_run.cpp src/ui/director_anim_panel.cpp src/ui/director_props.cpp src/director/props.cpp src/freecam/free_cam.cpp src/ui/project_audio.cpp src/clip_format.cpp)
target_link_libraries(gamepad_navigation PRIVATE replay_overlay)
set(ux_imgui third_party/imgui)
replay_unit(editor_ux editor_ux.cpp src/ui/editor_ui.cpp src/ui/first_run.cpp src/ui/director_anim_panel.cpp src/ui/director_props.cpp src/director/props.cpp src/freecam/free_cam.cpp src/ui/project_audio.cpp src/clip_format.cpp
    ${ux_imgui}/imgui.cpp ${ux_imgui}/imgui_widgets.cpp ${ux_imgui}/imgui_tables.cpp ${ux_imgui}/imgui_draw.cpp)
target_compile_definitions(editor_ux PRIVATE IMGUI_ENABLE_TEST_ENGINE)
target_include_directories(editor_ux PRIVATE ${ux_imgui})
target_compile_definitions(gamepad_navigation PRIVATE REPLAY_TEST_GAMEPAD_DRAIN)
target_link_libraries(host_input PRIVATE replay_overlay)
replay_unit(composition_warp composition_warp.cpp src/export/capture.cpp)
target_link_libraries(composition_warp PRIVATE replay_overlay)
replay_unit(overlay_text overlay_text.cpp src/export/capture.cpp src/ui/editor_ui.cpp src/ui/first_run.cpp src/ui/director_anim_panel.cpp src/ui/director_props.cpp src/director/props.cpp src/freecam/free_cam.cpp src/ui/project_audio.cpp
    src/clip_format.cpp src/settings.cpp ARGS ready)
target_link_libraries(overlay_text PRIVATE replay_overlay dxgi d3d12 dxguid)
add_test(NAME overlay_letters COMMAND overlay_text letters "${CMAKE_CURRENT_SOURCE_DIR}/editor/lang")
add_test(NAME editor_pictures COMMAND overlay_text pictures "${CMAKE_CURRENT_SOURCE_DIR}/editor/lang"
    "${CMAKE_CURRENT_BINARY_DIR}/editor-pictures")
set_tests_properties(overlay_letters editor_pictures PROPERTIES LABELS replay_unit TIMEOUT 300)
replay_unit(overlay_pixels overlay_pixels.cpp)
target_link_libraries(overlay_pixels PRIVATE replay_overlay)
replay_unit(fx_warp fx_warp.cpp src/fx/pipeline.cpp src/fx/cube.cpp)
target_link_libraries(fx_warp PRIVATE d3d12 dxgi dxguid d3dcompiler)
replay_unit(look_pass look_pass.cpp src/fx/look_pass.cpp src/clip_format.cpp)
target_link_libraries(look_pass PRIVATE d3d12 dxgi dxguid d3dcompiler)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/replay_editor/camera.hpp")
    replay_unit(camera_test camera_test.cpp)
    replay_unit(marker_test marker_test.cpp src/playback/markers.cpp src/freecam/free_cam.cpp)
    replay_unit(film_test film_test.cpp src/playback/markers.cpp src/freecam/free_cam.cpp src/clip_format.cpp)
    replay_unit(freecam_test freecam.cpp src/freecam/free_cam.cpp)
    replay_unit(frozen_flight frozen_flight_test.cpp ${replay_input_sources} src/freecam/free_cam.cpp
        src/settings.cpp src/ui/editor_ui.cpp src/ui/first_run.cpp src/ui/director_anim_panel.cpp src/ui/director_props.cpp src/director/props.cpp src/ui/project_audio.cpp src/clip_format.cpp
        ${ux_imgui}/imgui.cpp ${ux_imgui}/imgui_widgets.cpp ${ux_imgui}/imgui_tables.cpp ${ux_imgui}/imgui_draw.cpp)
    target_compile_definitions(frozen_flight PRIVATE IMGUI_ENABLE_TEST_ENGINE)
    target_include_directories(frozen_flight PRIVATE ${ux_imgui})
endif()

find_program(REPLAY_TEST_FFMPEG ffmpeg)
replay_unit(audio_lanes_test audio_lanes_test.cpp src/audio/audio.cpp src/audio/decoder.cpp src/audio/mixer.cpp
    src/export/audio_mix.cpp src/clip_format.cpp ARGS "${REPLAY_TEST_FFMPEG}")
replay_picture_codec(audio_lanes_test)
if(REPLAY_PICTURE_AV_INCLUDE AND REPLAY_FFMPEG_DIR AND encoder_dlls)
    add_custom_command(TARGET audio_lanes_test POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:audio_lanes_test>/ReplayEditor/ffmpeg"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${encoder_dlls}
                "$<TARGET_FILE_DIR:audio_lanes_test>/ReplayEditor/ffmpeg" VERBATIM)
endif()
add_executable(export_warp tests/export_warp.cpp src/controller/export_worker.cpp src/export/audio_mix.cpp src/audio/audio.cpp src/audio/decoder.cpp src/audio/mixer.cpp src/clip_format.cpp src/export/capture.cpp src/export/session.cpp)
replay_picture_codec(export_warp)
target_include_directories(export_warp PRIVATE include src)
target_compile_features(export_warp PRIVATE cxx_std_17)
target_compile_definitions(export_warp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(export_warp PRIVATE replay_overlay dxgi d3d12 dxguid)
set_property(GLOBAL APPEND PROPERTY replay_unit_targets export_warp)
foreach(mode cancel timeout slow-card)
    add_test(NAME export_${mode}_stall COMMAND export_warp --${mode}-stall)
    set_tests_properties(export_${mode}_stall PROPERTIES LABELS replay_unit TIMEOUT 30)
endforeach()
if(REPLAY_TEST_FFMPEG)
    add_executable(installed_record_export tests/installed_record_export.cpp src/clip_format.cpp)
    target_compile_features(installed_record_export PRIVATE cxx_std_17)
    target_compile_options(installed_record_export PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>")
    target_include_directories(installed_record_export PRIVATE include)
    target_link_libraries(installed_record_export PRIVATE dxgi d3d12)
    add_dependencies(installed_record_export ReplayEditor)
    set_property(GLOBAL APPEND PROPERTY replay_unit_targets installed_record_export)
    add_test(NAME installed_record_export COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}"
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_frozen_export COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=frozen
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_script_fullplay COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=script
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_script_1440p COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=script-1440p
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_script_3440x1440 COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=script-3440x1440
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_script_parity COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=script-parity
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_script_stills_movies COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=script-stills
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    add_test(NAME installed_script_audio_lanes COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:installed_record_export>"
        "-Dmod=$<TARGET_FILE:ReplayEditor>" "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -Dmode=script-audio-lanes
        -P "${PROJECT_SOURCE_DIR}/tests/installed_record_export.cmake")
    set_tests_properties(installed_record_export installed_frozen_export installed_script_fullplay installed_script_1440p installed_script_3440x1440 installed_script_parity installed_script_stills_movies installed_script_audio_lanes PROPERTIES LABELS replay_unit TIMEOUT 180)
    add_test(NAME export_look COMMAND "${CMAKE_COMMAND}" "-Dwarp=$<TARGET_FILE:export_warp>"
        "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/export_look.cmake")
    set_tests_properties(export_look PROPERTIES LABELS replay_unit)
    find_program(REPLAY_TEST_FFPROBE ffprobe)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(REPLAY_TEST_FFPROBE AND Python3_Interpreter_FOUND)
        add_test(NAME export_presets COMMAND "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/export_presets.py" "$<TARGET_FILE:export_warp>"
            "${REPLAY_TEST_FFMPEG}" "${REPLAY_TEST_FFPROBE}" "${CMAKE_BINARY_DIR}")
        set_tests_properties(export_presets PROPERTIES LABELS replay_unit TIMEOUT 180)
    endif()
    include(tests/milestone1.cmake)
    replay_unit(controller_export controller_export.cpp ${controller_sources} ARGS "${REPLAY_TEST_FFMPEG}")
    replay_picture_codec(controller_export)
    replay_unit(controller_movie_fixture controller_movie_fixture.cpp ${controller_sources} ARGS "${REPLAY_TEST_FFMPEG}")
    replay_picture_codec(controller_movie_fixture)
    target_link_libraries(controller_movie_fixture PRIVATE replay_overlay windowscodecs ole32 shell32)
    if(REPLAY_TEST_FFPROBE)
        add_test(NAME controller_hdr COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:controller_movie_fixture>"
            "-Dffmpeg=${REPLAY_TEST_FFMPEG}" "-Dffprobe=${REPLAY_TEST_FFPROBE}" -Dhdr=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/controller_movie.cmake")
        set_tests_properties(controller_hdr PROPERTIES LABELS replay_unit TIMEOUT 45)
    endif()
    add_test(NAME controller_cancel COMMAND controller_movie_fixture --cancel)
    set_tests_properties(controller_cancel PROPERTIES LABELS replay_unit TIMEOUT 30)
    add_test(NAME controller_movie COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:controller_movie_fixture>"
        "-Dffmpeg=${REPLAY_TEST_FFMPEG}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/controller_movie.cmake")
    set_tests_properties(controller_movie PROPERTIES LABELS replay_unit TIMEOUT 45)
    target_link_libraries(controller_export PRIVATE replay_overlay windowscodecs ole32 shell32)
    add_test(NAME controller_failed_retirement COMMAND controller_export "${REPLAY_TEST_FFMPEG}" retirement)
    add_test(NAME controller_lost_submission COMMAND controller_export "${REPLAY_TEST_FFMPEG}" lost-submission)
    add_test(NAME controller_stalled_queue COMMAND controller_export "${REPLAY_TEST_FFMPEG}" stalled-queue)
    add_test(NAME controller_export_fault COMMAND controller_export "${REPLAY_TEST_FFMPEG}" worker-fault)
    set_tests_properties(controller_failed_retirement controller_lost_submission controller_stalled_queue controller_export_fault
        PROPERTIES LABELS replay_unit TIMEOUT 15)
    add_test(NAME export_warp COMMAND export_warp "${REPLAY_TEST_FFMPEG}")
    set_tests_properties(export_warp PROPERTIES LABELS replay_unit)
    replay_unit(frozen_shot_controller frozen_shot_controller.cpp ${controller_sources} ARGS "${REPLAY_TEST_FFMPEG}")
    replay_picture_codec(frozen_shot_controller)
    target_link_libraries(frozen_shot_controller PRIVATE replay_overlay d3d12 dxgi dxguid windowscodecs ole32 shell32)
    set_tests_properties(frozen_shot_controller PROPERTIES LABELS replay_unit TIMEOUT 45)
    add_test(NAME frozen_shot_script COMMAND frozen_shot_controller "${REPLAY_TEST_FFMPEG}" --script)
    add_test(NAME frozen_shot_slow COMMAND frozen_shot_controller "${REPLAY_TEST_FFMPEG}" --slow)
    set_tests_properties(frozen_shot_script frozen_shot_slow PROPERTIES LABELS replay_unit TIMEOUT 45)
endif()

set(REPLAY_TEST_TITLE "" CACHE FILEPATH "Optional offline title PE for ped and vehicle reader fixtures")
if(REPLAY_TEST_TITLE)
    replay_unit(ped_reader_test ped_reader_test.cpp src/entities/ped_reader.cpp ARGS "${REPLAY_TEST_TITLE}")
    replay_unit(vehicle_reader_test vehicle_reader_test.cpp src/entities/vehicle_reader.cpp ARGS "${REPLAY_TEST_TITLE}")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/world_reader_test.cpp")
    replay_unit(world_reader_test world_reader_test.cpp src/world/world_reader.cpp)
endif()

set_tests_properties(catalogs clip_format PROPERTIES LABELS replay_unit)
replay_unit(scene_camera_test scene_camera_test.cpp src/playback/markers.cpp src/freecam/free_cam.cpp)
replay_unit(recording_controller recording_controller.cpp ${controller_sources}
    src/controller/recording_modules.cpp src/controller/recorded_export.cpp src/recorder/snapshot_file_sink.cpp src/recorder/scene_history.cpp src/recorder/take.cpp
    src/recorder/reader_track_source.cpp src/entities/ped_reader.cpp
    src/entities/vehicle_reader.cpp src/world/world_reader.cpp)
target_link_libraries(recording_controller PRIVATE replay_overlay windowscodecs ole32 shell32)
add_executable(movies_stills_test tests/movies_stills_test.cpp ${controller_sources}
    src/controller/recording_modules.cpp src/controller/recorded_export.cpp
    src/recorder/snapshot_file_sink.cpp src/recorder/scene_history.cpp src/recorder/take.cpp src/recorder/reader_track_source.cpp
    src/entities/ped_reader.cpp src/entities/vehicle_reader.cpp src/world/world_reader.cpp)
target_include_directories(movies_stills_test PRIVATE include src)
target_compile_features(movies_stills_test PRIVATE cxx_std_17)
target_compile_definitions(movies_stills_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(movies_stills_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG;/utf-8>")
replay_picture_codec(movies_stills_test)
target_link_libraries(movies_stills_test PRIVATE replay_overlay dxgi d3d12 dxguid windowscodecs ole32 shell32)
set_property(GLOBAL APPEND PROPERTY replay_unit_targets movies_stills_test)
if(REPLAY_PICTURE_AV_INCLUDE AND REPLAY_FFMPEG_DIR AND encoder_dlls)
    add_custom_command(TARGET movies_stills_test POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:movies_stills_test>/ReplayEditor/ffmpeg"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${encoder_dlls}
                "$<TARGET_FILE_DIR:movies_stills_test>/ReplayEditor/ffmpeg" VERBATIM)
endif()
add_test(NAME movies_browser COMMAND movies_stills_test browser)
set_tests_properties(movies_browser PROPERTIES LABELS replay_unit TIMEOUT 30)
if(REPLAY_TEST_FFMPEG)
    add_test(NAME still_export_parity COMMAND movies_stills_test parity "${REPLAY_TEST_FFMPEG}")
    set_tests_properties(still_export_parity PROPERTIES LABELS replay_unit TIMEOUT 60)
endif()
add_test(NAME recorded_project_pictures COMMAND recording_controller pictures)
set_tests_properties(recorded_project_pictures PROPERTIES LABELS replay_unit)
if(REPLAY_TEST_FFMPEG AND REPLAY_TEST_FFPROBE)
    add_test(NAME installed_project_export COMMAND "${CMAKE_COMMAND}"
        "-Dwriter=$<TARGET_FILE:picture_warp>" "-Dfixture=$<TARGET_FILE:recording_controller>"
        "-Dffmpeg=${REPLAY_TEST_FFMPEG}" "-Dffprobe=${REPLAY_TEST_FFPROBE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/installed_project_export.cmake")
    set_tests_properties(installed_project_export PROPERTIES LABELS replay_unit TIMEOUT 120)
endif()
add_test(NAME recording_media_only COMMAND recording_controller media)
add_test(NAME recording_without_buffer COMMAND recording_controller nobuffer)
set_tests_properties(recording_without_buffer PROPERTIES LABELS replay_unit TIMEOUT 60)
set_tests_properties(recording_media_only PROPERTIES LABELS replay_unit)

replay_picture_codec(recording_controller)
if(REPLAY_TEST_FFMPEG)
    replay_unit(v4_scene_controller_test v4_scene_controller_test.cpp ${controller_sources}
        src/controller/recording_modules.cpp src/controller/recorded_export.cpp src/recorder/snapshot_file_sink.cpp src/recorder/scene_history.cpp src/recorder/take.cpp
        src/recorder/reader_track_source.cpp src/entities/ped_reader.cpp
        src/entities/vehicle_reader.cpp src/world/world_reader.cpp
        ARGS "${REPLAY_TEST_FFMPEG}")
    replay_picture_codec(v4_scene_controller_test)
    target_link_libraries(v4_scene_controller_test PRIVATE replay_overlay dxgi d3d12 dxguid windowscodecs ole32 shell32)
    set_tests_properties(v4_scene_controller_test PROPERTIES TIMEOUT 60)
    add_test(NAME v4_scene_unload COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" unload)
    add_test(NAME v4_scene_fault COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" fault)
    add_test(NAME v4_scene_legacy_v1 COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" legacy-v1)
    add_test(NAME v4_scene_flight COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" scene-flight)
    add_test(NAME v4_scene_late_attach COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" late-attach)
    add_test(NAME v4_pose_controller COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" pose-attach)
    add_test(NAME v4_scene_markers COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" markers-modes)
    add_test(NAME v4_scene_film_moves COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" film-moves)
    set_tests_properties(v4_scene_film_moves PROPERTIES LABELS replay_unit TIMEOUT 90)
    add_test(NAME v4_scene_live_look COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" live-look)
    add_test(NAME v4_scene_live_look_no_depth COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" live-look-no-depth)
    set_tests_properties(v4_scene_live_look v4_scene_live_look_no_depth PROPERTIES LABELS replay_unit TIMEOUT 90)
    add_test(NAME v4_scene_mixed_project COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" mixed-project)
    add_test(NAME v4_scene_no_host COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" no-host)
    add_test(NAME v4_scene_puppet_fail COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" puppet-fail)
    add_test(NAME v4_scene_resilient_budget COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" resilient-budget)
    add_test(NAME v4_scene_ready_timeout COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" ready-timeout)
    add_test(NAME v4_scene_appearance_pinned COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" appearance-pinned)
    add_test(NAME v4_scene_large_coords_camera COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" large-coords-camera)
    add_test(NAME v4_scene_default_codec_exports COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" default-codec-exports)
    add_test(NAME v4_scene_codecs_filters_still COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" codecs-filters-still "${REPLAY_TEST_FFPROBE}")
    add_test(NAME v4_scene_live_settings_editing COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" live-settings-editing "${CMAKE_CURRENT_SOURCE_DIR}/editor/lang")
    add_test(NAME v4_scene_paint_crowd_props COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" paint-crowd-props)
    add_test(NAME v4_scene_compat_v2_v3 COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" compat-v2-v3)
    add_test(NAME v4_scene_film COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" film)
    add_test(NAME v4_scene_lost COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" scene-lost)
    foreach(seed 1 13 16 101)
        add_test(NAME v4_scene_anything_${seed} COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" anything ${seed} 8)
        set_tests_properties(v4_scene_anything_${seed} PROPERTIES LABELS replay_unit TIMEOUT 120)
    endforeach()
    add_test(NAME v4_scene_first_use COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" first-use)
    add_test(NAME v4_scene_ultrawide_export COMMAND v4_scene_controller_test "${REPLAY_TEST_FFMPEG}" ultrawide-export "${REPLAY_TEST_FFPROBE}")
    set_tests_properties(v4_scene_film v4_scene_lost v4_scene_fault v4_scene_unload v4_scene_legacy_v1 v4_scene_flight v4_scene_late_attach v4_pose_controller v4_scene_markers v4_scene_mixed_project v4_scene_no_host v4_scene_puppet_fail v4_scene_resilient_budget v4_scene_ready_timeout v4_scene_appearance_pinned v4_scene_large_coords_camera v4_scene_default_codec_exports v4_scene_codecs_filters_still v4_scene_live_settings_editing v4_scene_paint_crowd_props v4_scene_compat_v2_v3 v4_scene_ultrawide_export v4_scene_first_use PROPERTIES LABELS replay_unit TIMEOUT 90)

    replay_unit(parity_100_test parity_100_test.cpp
        src/clip_format.cpp src/settings.cpp src/stills.cpp src/movies.cpp src/fx/cube.cpp
        src/picture/format.cpp src/picture/codec.cpp src/picture/track.cpp src/playback/markers.cpp
        src/freecam/free_cam.cpp src/export/session.cpp src/export/capture.cpp src/export/audio_mix.cpp
        src/audio/decoder.cpp src/audio/mixer.cpp)
    replay_picture_codec(parity_100_test)
    target_link_libraries(parity_100_test PRIVATE replay_overlay dxgi d3d12 dxguid windowscodecs ole32 shell32)
    set_tests_properties(parity_100_test PROPERTIES TIMEOUT 60)

    replay_unit(frozen_capture_formats frozen_capture_formats.cpp ${controller_sources}
        src/controller/recording_modules.cpp src/controller/recorded_export.cpp src/recorder/snapshot_file_sink.cpp src/recorder/scene_history.cpp src/recorder/take.cpp
        src/recorder/reader_track_source.cpp src/entities/ped_reader.cpp
        src/entities/vehicle_reader.cpp src/world/world_reader.cpp
        ARGS "${REPLAY_TEST_FFMPEG}")
    replay_picture_codec(frozen_capture_formats)
    target_link_libraries(frozen_capture_formats PRIVATE replay_overlay d3d12 dxgi dxguid windowscodecs ole32 shell32)
    set_tests_properties(frozen_capture_formats PROPERTIES TIMEOUT 90)
endif()
replay_unit(director_controller_test director_controller_test.cpp ${controller_sources}
    src/controller/recording_modules.cpp src/controller/recorded_export.cpp src/recorder/snapshot_file_sink.cpp src/recorder/scene_history.cpp src/recorder/take.cpp
    src/recorder/reader_track_source.cpp src/entities/ped_reader.cpp
    src/entities/vehicle_reader.cpp src/world/world_reader.cpp)
replay_picture_codec(director_controller_test)
target_link_libraries(director_controller_test PRIVATE replay_overlay d3d12 dxgi dxguid windowscodecs ole32 shell32)
set_tests_properties(director_controller_test PROPERTIES TIMEOUT 60)
add_test(NAME director_controller_epoch_loss COMMAND director_controller_test epoch-loss)
add_test(NAME director_controller_close_editor COMMAND director_controller_test close-editor)
add_test(NAME director_controller_anims COMMAND director_controller_test anims)
add_test(NAME director_controller_no_host COMMAND director_controller_test no-host)
add_test(NAME director_controller_queries COMMAND director_controller_test queries)
add_test(NAME director_controller_props COMMAND director_controller_test props)
add_test(NAME director_controller_flight COMMAND director_controller_test flight)
set_tests_properties(director_controller_anims director_controller_epoch_loss director_controller_close_editor director_controller_no_host director_controller_queries director_controller_props director_controller_flight PROPERTIES LABELS replay_unit TIMEOUT 60)
if(REPLAY_TEST_FFMPEG)
    add_test(NAME director_controller_export_parity COMMAND director_controller_test export-parity "${REPLAY_TEST_FFMPEG}")
    set_tests_properties(director_controller_export_parity PROPERTIES LABELS replay_unit TIMEOUT 90)
endif()
get_property(unit_targets GLOBAL PROPERTY replay_unit_targets)
add_custom_target(replay_unit_tests
    COMMAND "${CMAKE_CTEST_COMMAND}" -C "$<CONFIG>" -L "^replay_unit$" --output-on-failure
    DEPENDS ${unit_targets} i18n_tests clip_format_tests
    USES_TERMINAL VERBATIM)

# Films of made-up pictures under bad conditions. The NVIDIA card is hidden, so these runs show
# what a PC without one does and leave the card alone.
add_executable(export_robust tests/export_robust.cpp src/export/audio_mix.cpp src/audio/audio.cpp src/audio/decoder.cpp
    src/audio/mixer.cpp src/clip_format.cpp src/export/capture.cpp src/export/session.cpp src/playback/markers.cpp
    src/freecam/free_cam.cpp src/controller/export_worker.cpp)
target_include_directories(export_robust PRIVATE include src)
target_compile_features(export_robust PRIVATE cxx_std_17)
target_compile_definitions(export_robust PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(export_robust PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
target_link_libraries(export_robust PRIVATE replay_overlay d3d12 dxgi dxguid)
add_dependencies(replay_unit_tests export_robust)
if(REPLAY_TEST_FFMPEG AND REPLAY_TEST_FFPROBE)
    foreach(mode encoders drive ending longpaths powercut tenminutes shapes shutter timing hdr)
        add_test(NAME export_robust_${mode} COMMAND export_robust "${REPLAY_TEST_FFMPEG}" ${mode})
        set_tests_properties(export_robust_${mode} PROPERTIES LABELS replay_unit TIMEOUT 240
            ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1;REPLAY_EDITOR_NO_CARD_ENCODER=1")
    endforeach()
    set_tests_properties(v4_scene_ultrawide_export PROPERTIES TIMEOUT 960) # Makes seven films and reads them; ten minutes on a full processor.
endif()
# A card's driver must not decide whether these tests pass: they make their films on the processor.
# export_robust_encoders is the one that asks the cards themselves.
get_property(all_tests DIRECTORY PROPERTY TESTS)
foreach(name ${all_tests})
    if(NOT name STREQUAL "export_robust_encoders")
        set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT "REPLAY_EDITOR_NO_CARD_ENCODER=1")
    endif()
endforeach()
if(TEST export_robust_encoders)
    set_tests_properties(export_robust_encoders PROPERTIES ENVIRONMENT "CUDA_VISIBLE_DEVICES=-1")
endif()
