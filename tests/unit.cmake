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
replay_unit(scene_freeze_fake scene_freeze_fake.cpp)
replay_unit(audio_test audio_test.cpp src/audio/audio.cpp src/audio/audio_host.cpp src/recorder/recorder.cpp)
replay_unit(controller_load controller_load.cpp ARGS "$<TARGET_FILE:ReplayEditor>")
add_dependencies(controller_load ReplayEditor)
replay_unit(settings_test settings_test.cpp src/settings.cpp)
foreach(fault present-cpp input-seh worker-seh audio-seh)
    add_test(NAME controller_fault_${fault} COMMAND controller_load "$<TARGET_FILE:ReplayEditor>" ${fault})
    set_tests_properties(controller_fault_${fault} PROPERTIES LABELS replay_unit TIMEOUT 15)
endforeach()
set(controller_sources src/controller/controller.cpp src/controller/frozen_camera.cpp src/export/audio_mix.cpp src/ui/project_audio.cpp src/clip_format.cpp src/playback/markers.cpp src/picture/track.cpp src/picture/codec.cpp src/settings.cpp src/controller/editing.cpp src/projects.cpp src/gallery.cpp src/recorder/entity_tracks.cpp
    src/controller/export_worker.cpp src/export/session.cpp src/export/capture.cpp src/input/hotkeys.cpp
    src/input/editor_input.cpp src/input/host_input.cpp src/input/gamepad_navigation.cpp src/ui/editor_ui.cpp src/freecam/free_cam.cpp
    src/audio/audio.cpp src/audio/audio_host.cpp src/recorder/recorder.cpp)
replay_unit(controller_test controller_test.cpp ${controller_sources})
replay_picture_codec(controller_test)
replay_unit(controller_edit controller_edit.cpp ${controller_sources})
target_link_libraries(controller_edit PRIVATE replay_overlay)
target_link_libraries(controller_test PRIVATE replay_overlay)
add_test(NAME controller_legacy COMMAND controller_test legacy)
set_tests_properties(controller_legacy PROPERTIES LABELS replay_unit)

replay_unit(recorder_test recorder_test.cpp src/recorder/recorder.cpp)
replay_unit(entity_tracks_test entity_tracks_test.cpp src/recorder/entity_tracks.cpp src/recorder/reader_track_source.cpp
    src/recorder/recorder.cpp src/recorder/snapshot_file_sink.cpp src/clip_format.cpp
    src/entities/ped_reader.cpp src/entities/vehicle_reader.cpp src/world/world_reader.cpp
    ARGS "${CMAKE_CURRENT_BINARY_DIR}/entity-tracks.vclip")
replay_unit(snapshot_file_test snapshot_file_test.cpp src/recorder/snapshot_file_sink.cpp src/clip_format.cpp)
replay_unit(input_routing input_routing.cpp)
replay_unit(picture_warp picture_warp.cpp src/clip_format.cpp src/picture/format.cpp src/picture/track.cpp src/picture/codec.cpp src/export/capture.cpp)
replay_picture_codec(picture_warp)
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
replay_unit(playback_frame_clip playback_frame_clip.cpp)
replay_unit(shot_list_test shot_list_test.cpp src/clip_format.cpp)
replay_unit(marker_format_test marker_format_test.cpp src/clip_format.cpp)
replay_unit(timeline_seek_test timeline_seek_test.cpp src/projects.cpp src/clip_format.cpp src/ui/editor_ui.cpp src/ui/project_audio.cpp src/settings.cpp)
target_link_libraries(timeline_seek_test PRIVATE replay_overlay)
replay_unit(projects_tests projects_tests.cpp src/projects.cpp src/gallery.cpp src/clip_format.cpp)
set(replay_input_sources src/input/editor_input.cpp src/input/host_input.cpp src/input/gamepad_navigation.cpp)
add_executable(hotkey_tests tests/hotkeys.cpp src/input/hotkeys.cpp ${replay_input_sources})
target_include_directories(hotkey_tests PRIVATE include)
target_link_libraries(hotkey_tests PRIVATE replay_overlay)
add_test(NAME hotkeys COMMAND hotkey_tests)
set_tests_properties(hotkeys PROPERTIES LABELS replay_unit)
set_property(GLOBAL APPEND PROPERTY replay_unit_targets hotkey_tests)
replay_unit(host_input host_input.cpp ${replay_input_sources})
replay_unit(gamepad_navigation gamepad_navigation.cpp ${replay_input_sources} src/ui/editor_ui.cpp src/ui/project_audio.cpp src/clip_format.cpp)
target_link_libraries(gamepad_navigation PRIVATE replay_overlay)
set(ux_imgui third_party/imgui)
replay_unit(editor_ux editor_ux.cpp src/ui/editor_ui.cpp src/ui/project_audio.cpp src/clip_format.cpp
    ${ux_imgui}/imgui.cpp ${ux_imgui}/imgui_widgets.cpp ${ux_imgui}/imgui_tables.cpp ${ux_imgui}/imgui_draw.cpp)
target_compile_definitions(editor_ux PRIVATE IMGUI_ENABLE_TEST_ENGINE)
target_include_directories(editor_ux PRIVATE ${ux_imgui})
target_compile_definitions(gamepad_navigation PRIVATE REPLAY_TEST_GAMEPAD_DRAIN)
target_link_libraries(host_input PRIVATE replay_overlay)
replay_unit(composition_warp composition_warp.cpp src/export/capture.cpp)
target_link_libraries(composition_warp PRIVATE replay_overlay)
replay_unit(overlay_pixels overlay_pixels.cpp)
target_link_libraries(overlay_pixels PRIVATE replay_overlay)
replay_unit(fx_warp fx_warp.cpp src/fx/pipeline.cpp src/fx/cube.cpp)
target_link_libraries(fx_warp PRIVATE d3d12 dxgi dxguid d3dcompiler)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/replay_editor/camera.hpp")
    replay_unit(camera_test camera_test.cpp)
    replay_unit(marker_test marker_test.cpp src/playback/markers.cpp src/freecam/free_cam.cpp)
    replay_unit(freecam_test freecam.cpp src/freecam/free_cam.cpp)
endif()

find_program(REPLAY_TEST_FFMPEG ffmpeg)
add_executable(export_warp tests/export_warp.cpp src/controller/export_worker.cpp src/export/audio_mix.cpp src/clip_format.cpp src/export/capture.cpp src/export/session.cpp)
target_include_directories(export_warp PRIVATE include src)
target_compile_features(export_warp PRIVATE cxx_std_17)
target_compile_definitions(export_warp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(export_warp PRIVATE replay_overlay dxgi d3d12 dxguid)
set_property(GLOBAL APPEND PROPERTY replay_unit_targets export_warp)
foreach(mode cancel timeout)
    add_test(NAME export_${mode}_stall COMMAND export_warp --${mode}-stall)
    set_tests_properties(export_${mode}_stall PROPERTIES LABELS replay_unit TIMEOUT 15)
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
    set_tests_properties(installed_record_export installed_frozen_export PROPERTIES LABELS replay_unit TIMEOUT 60)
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
    target_link_libraries(controller_movie_fixture PRIVATE replay_overlay windowscodecs ole32)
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
    target_link_libraries(controller_export PRIVATE replay_overlay windowscodecs ole32)
    add_test(NAME controller_failed_retirement COMMAND controller_export "${REPLAY_TEST_FFMPEG}" retirement)
    add_test(NAME controller_lost_submission COMMAND controller_export "${REPLAY_TEST_FFMPEG}" lost-submission)
    add_test(NAME controller_stalled_queue COMMAND controller_export "${REPLAY_TEST_FFMPEG}" stalled-queue)
    add_test(NAME controller_export_fault COMMAND controller_export "${REPLAY_TEST_FFMPEG}" worker-fault)
    set_tests_properties(controller_failed_retirement controller_lost_submission controller_stalled_queue controller_export_fault
        PROPERTIES LABELS replay_unit TIMEOUT 15)
    add_test(NAME export_warp COMMAND export_warp "${REPLAY_TEST_FFMPEG}")
    set_tests_properties(export_warp PROPERTIES LABELS replay_unit)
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
    src/controller/recording_modules.cpp src/controller/recorded_export.cpp src/recorder/snapshot_file_sink.cpp src/picture/format.cpp
    src/recorder/entity_tracks.cpp src/recorder/reader_track_source.cpp src/entities/ped_reader.cpp
    src/entities/vehicle_reader.cpp src/world/world_reader.cpp)
target_link_libraries(recording_controller PRIVATE replay_overlay)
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
set_tests_properties(recording_media_only PROPERTIES LABELS replay_unit)

replay_picture_codec(recording_controller)
get_property(unit_targets GLOBAL PROPERTY replay_unit_targets)
add_custom_target(replay_unit_tests
    COMMAND "${CMAKE_CTEST_COMMAND}" -C "$<CONFIG>" -L "^replay_unit$" --output-on-failure
    DEPENDS ${unit_targets} i18n_tests clip_format_tests
    USES_TERMINAL VERBATIM)
