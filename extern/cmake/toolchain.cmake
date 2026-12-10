message(STATUS "Build Type: ${CMAKE_BUILD_TYPE}")

if (NOT PLATFORM_SWITCH)
    message(FATAL_ERROR "Please set build target: -DPLATFORM_SWITCH=ON")
endif ()

add_definitions(-DPLATFORM_SWITCH)
message(STATUS "building for SWITCH")
set(USE_GLFW ON)
set(USE_DEKO3D ON)

if (NOT DEFINED ENV{DEVKITPRO})
    message(FATAL_ERROR "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif ()
set(DEVKITPRO $ENV{DEVKITPRO} CACHE BOOL "DEVKITPRO")
set(__SWITCH__ ON)
add_compile_definitions("HAS_SOCKLEN_T=1") # Requires by GitHub Workflow for Enet
set(CMAKE_C_FLAGS "-I${DEVKITPRO}/libnx/include -I${DEVKITPRO}/portlibs/switch/include")
set(CMAKE_CXX_FLAGS "${CMAKE_C_FLAGS}")
include(${DEVKITPRO}/cmake/Switch.cmake REQUIRED)

# Graphics backend: deko3d
message(STATUS "USE_DEKO3D")
set(BOREALIS_USE_DEKO3D ON)

# GLFW for input and the window
add_definitions(-D__GLFW__)

# switch platform
# glsl -> deko3d dksh
function(gen_dksh romfs_dir)
    find_program(NX_UAM_EXE NAMES uam HINTS "${DEVKITPRO}/tools/bin")
    if (NOT NX_UAM_EXE)
        message(FATAL_ERROR "Could not find uam: try installing uam")
    endif()
    if (NOT DEFINED BOREALIS_LIBRARY)
        message(FATAL_ERROR BOREALIS_LIBRARY is not defined)
    endif ()

    set(NANOVG_SHADER_BASE "${BOREALIS_LIBRARY}/lib/extern/nanovg/deko3d/shaders")

    file(MAKE_DIRECTORY "${romfs_dir}")
    execute_process(COMMAND ${NX_UAM_EXE} -s vert -o "${romfs_dir}/fill_vsh.dksh" "${NANOVG_SHADER_BASE}/fill_vsh.glsl" TIMEOUT 5)
    execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/fill_aa_fsh.dksh" "${NANOVG_SHADER_BASE}/fill_aa_fsh.glsl" TIMEOUT 5)
    execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/fill_fsh.dksh" "${NANOVG_SHADER_BASE}/fill_fsh.glsl" TIMEOUT 5)

    execute_process(COMMAND ${NX_UAM_EXE} -s vert -o "${romfs_dir}/basic_vsh.dksh" "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d/basic_vsh.glsl" TIMEOUT 5)
    execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/color_fsh.dksh" "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d/color_fsh.glsl" TIMEOUT 5)
    execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/texture_fsh.dksh" "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d/texture_fsh.glsl" TIMEOUT 5)
    if (ENABLE_UPSCALING)
        execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/upscaling_fsh.dksh" "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d/upscaling_fsh.glsl" TIMEOUT 5)
        execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/rcas_fsh.dksh" "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d/rcas_fsh.glsl" TIMEOUT 5)
        execute_process(COMMAND ${NX_UAM_EXE} -s frag -o "${romfs_dir}/upscaling_pass_fsh.dksh" "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d/upscaling_pass_fsh.glsl" TIMEOUT 5)
    endif ()
endfunction()
