cmake_minimum_required(VERSION 3.21)
project(AILipSyncAudio2Face LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The Audio2Face runner currently targets Win64 with MSVC.")
endif()

set(AUDIO2X_SDK_DIR "" CACHE PATH "Built NVIDIA SDK audio2x-sdk directory (include/, lib/, bin/)")
foreach(sdk_file include/audio2face/audio2face.h lib/audio2x.lib bin/audio2x.dll)
    if(NOT EXISTS "${AUDIO2X_SDK_DIR}/${sdk_file}")
        message(FATAL_ERROR "Set AUDIO2X_SDK_DIR to the built SDK directory; missing ${sdk_file}")
    endif()
endforeach()

add_executable(AILipSyncAudio2Face main.cpp)
# The editor launches this executable from the plugin directory.
set(AILIPSYNC_RUNNER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../Plugins/AILipSyncPlugin/ThirdParty/Win64")
set_target_properties(AILipSyncAudio2Face PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${AILIPSYNC_RUNNER_DIR}>")
target_compile_features(AILipSyncAudio2Face PRIVATE cxx_std_20)
target_compile_options(AILipSyncAudio2Face PRIVATE /utf-8 /W4)
target_include_directories(AILipSyncAudio2Face PRIVATE
    "${AUDIO2X_SDK_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../Plugins/AILipSyncPlugin/Source/AILipSyncEditor/Public")
target_link_libraries(AILipSyncAudio2Face PRIVATE "${AUDIO2X_SDK_DIR}/lib/audio2x.lib")
add_custom_command(TARGET AILipSyncAudio2Face POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${AUDIO2X_SDK_DIR}/bin/audio2x.dll" "$<TARGET_FILE_DIR:AILipSyncAudio2Face>")
