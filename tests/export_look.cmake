# SPDX-License-Identifier: GPL-3.0-only
string(RANDOM LENGTH 12 suffix)
set(movie "${CMAKE_CURRENT_BINARY_DIR}/look-${suffix}.mkv")
set(raw "${movie}.rgb")
execute_process(COMMAND "${warp}" "${ffmpeg}" "${movie}" ffv1 "" sdr8 noir
    RESULT_VARIABLE result)
if(result EQUAL 0)
    execute_process(COMMAND "${ffmpeg}" -v error -i "${movie}" -pix_fmt rgb24 -f rawvideo "${raw}"
        RESULT_VARIABLE result)
endif()
if(result EQUAL 0)
    file(READ "${raw}" red LIMIT 3 HEX)
    math(EXPR frame_bytes "66 * 258 * 3")
    file(READ "${raw}" green OFFSET ${frame_bytes} LIMIT 3 HEX)
endif()
file(REMOVE "${movie}" "${raw}")
# Red and green convert to luma (.213 and .715), then receive the contrast curve of 1.2.
if(NOT result EQUAL 0 OR NOT red MATCHES "^(2d|2e)(2d|2e)(2d|2e)$" OR
        NOT green MATCHES "^(bd|be|bf)(bd|be|bf)(bd|be|bf)$")
    message(FATAL_ERROR "Noir FFV1 export failed, decoded RGB ${red} / ${green}")
endif()
