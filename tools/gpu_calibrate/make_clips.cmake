# cmake -DFFMPEG=<ffmpeg.exe> -DOUT=<dir> -P make_clips.cmake
# Generates the two gpu_calibrate test clips (same commands as README.md).
set(_msg "package_gpu_calibrate: ffmpeg with libx264 and libx265 is needed to generate the clips; set -DPLAYER_CLIP_FFMPEG=<path to ffmpeg.exe>")
if(NOT FFMPEG OR NOT EXISTS "${FFMPEG}")
    message(FATAL_ERROR "${_msg}")
endif()
execute_process(COMMAND "${FFMPEG}" -hide_banner -encoders
    OUTPUT_VARIABLE _enc ERROR_VARIABLE _encerr RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${_msg} (could not run ${FFMPEG}: ${_encerr})")
endif()
foreach(_e libx265 libx264)
    if(NOT _enc MATCHES "${_e}")
        message(FATAL_ERROR "${_msg} (found ${FFMPEG} without ${_e})")
    endif()
endforeach()
file(MAKE_DIRECTORY "${OUT}")
function(encode enc bitrate file)
    execute_process(COMMAND "${FFMPEG}" -y -loglevel error
        -f lavfi -i testsrc2=size=3840x2160:rate=30 -t 10 -pix_fmt yuv420p
        -c:v ${enc} -preset fast -b:v ${bitrate} "${OUT}/${file}"
        RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "package_gpu_calibrate: ffmpeg failed generating ${file} (exit ${rc})")
    endif()
endfunction()
encode(libx265 20M hevc_4k30.mp4)
encode(libx264 25M h264_4k30.mp4)
