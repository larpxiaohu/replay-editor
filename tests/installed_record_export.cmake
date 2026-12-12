# SPDX-License-Identifier: GPL-3.0-only
string(RANDOM LENGTH 12 suffix)
set(root "${CMAKE_CURRENT_BINARY_DIR}/installed-${suffix}")
file(MAKE_DIRECTORY "${root}/mods/ReplayEditor/ffmpeg")
file(COPY "${mod}" DESTINATION "${root}/mods")
file(COPY "${ffmpeg}" DESTINATION "${root}/mods/ReplayEditor/ffmpeg")
execute_process(COMMAND "${fixture}" "${root}/mods/ReplayEditor.dll" "${root}/profile" ${mode}
    WORKING_DIRECTORY "${root}" COMMAND_ERROR_IS_FATAL ANY)
file(GLOB movies "${root}/profile/ReplayEditor/exports/*.mkv")
list(LENGTH movies count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "Expected one export from the installed DLL")
endif()
execute_process(COMMAND "${ffmpeg}" -v error -i "${movies}" -vf "crop=1:1:0:0" -f rawvideo
    -pix_fmt rgb24 "${root}/pixels" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${root}/pixels" pixels HEX)
if(mode STREQUAL "frozen")
    # Fake renderer maps camera X to green. At 0 s the shot is blue and
    # from 1 s onward it is cyan. Intermediate green proves dolly motion.
    if(NOT pixels MATCHES "^0000ff" OR NOT pixels MATCHES "00ffff$" OR
       NOT pixels MATCHES "00[3-9a-c][0-9a-f]ff")
        message(FATAL_ERROR "Frozen export did not traverse the authored camera path")
    endif()
elseif(NOT pixels MATCHES "^(ff0000)+$")
    message(FATAL_ERROR "Export contains pixels other than the recorded red frames")
endif()
file(REMOVE_RECURSE "${root}")
