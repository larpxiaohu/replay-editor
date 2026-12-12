find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND REPLAY_TEST_FFPROBE)
    # Same entry point and controller as the mod, with synthetic module adapters.
    add_library(milestone1_mod MODULE src/controller/bootstrap.cpp tests/milestone_modules.cpp
        ${controller_sources} src/gallery.cpp src/clip_format.cpp src/picture/format.cpp
        src/recorder/entity_tracks.cpp src/recorder/snapshot_file_sink.cpp)
    target_include_directories(milestone1_mod PRIVATE include src)
    target_link_libraries(milestone1_mod PRIVATE replay_overlay)
    target_compile_features(milestone1_mod PRIVATE cxx_std_17)
    target_compile_definitions(milestone1_mod PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    add_executable(milestone1_host tests/milestone_host.cpp)
    target_include_directories(milestone1_host PRIVATE include)
    foreach(target milestone1_mod milestone1_host)
        target_compile_options(${target} PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG;/utf-8>"
            "$<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-UNDEBUG>")
    endforeach()
    add_dependencies(milestone1_host milestone1_mod)
    add_test(NAME milestone1 COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/milestone1.py"
        "$<TARGET_FILE:milestone1_host>" "$<TARGET_FILE:milestone1_mod>" "${REPLAY_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}" "${REPLAY_TEST_FFPROBE}")
    set_tests_properties(milestone1 PROPERTIES LABELS replay_unit TIMEOUT 100)
    set_property(GLOBAL APPEND PROPERTY replay_unit_targets milestone1_host)
endif()
