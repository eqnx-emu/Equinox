# Optional: join a tailnet from inside Equinox (prototype). Links the
# tailscale-nx engine (github.com/eqnx-emu/tailscale-nx) as a prebuilt static
# library of a fixed version and SHA-256, so this build needs no Rust, and
# binds the app's socket calls to its socket layer with --wrap
# (app/src/tailscale). Off by default: then nothing of it is built.
#
#   -DEQX_TAILSCALE=ON
#   -DEQX_TAILSCALE_URL=file:///path/to/tailscale-nx-embed-<version>.tar.gz
#     (a local build of `make embed-lib` in tailscale-nx; same SHA-256)

option(EQX_TAILSCALE "Switch: join a tailnet from inside Equinox (prototype)" OFF)
if (NOT EQX_TAILSCALE)
    return()
endif ()
if (NOT PLATFORM_SWITCH)
    message(FATAL_ERROR "EQX_TAILSCALE is for the Switch build")
endif ()

set(EQX_TAILSCALE_VERSION 1.4.2)
set(EQX_TAILSCALE_SHA256 8754812caf782312f07f99c4d458e753ea36f3f717b9c176486d518ff83d4d1a)
set(EQX_TAILSCALE_URL
    "https://github.com/eqnx-emu/tailscale-nx/releases/download/embed-v${EQX_TAILSCALE_VERSION}/tailscale-nx-embed-${EQX_TAILSCALE_VERSION}.tar.gz"
    CACHE STRING "Where the tailscale-nx embed package comes from")

set(_tsnx_name tailscale-nx-embed-${EQX_TAILSCALE_VERSION})
set(_tsnx_archive "${CMAKE_BINARY_DIR}/${_tsnx_name}.tar.gz")
# One folder per hash: a new package is never mixed with an older extract.
set(_tsnx_root "${CMAKE_BINARY_DIR}/tailscale-nx-${EQX_TAILSCALE_SHA256}")
set(_tsnx_dir "${_tsnx_root}/${_tsnx_name}")
if (NOT EXISTS "${_tsnx_dir}/lib/libtsnx_embed.a")
    file(DOWNLOAD "${EQX_TAILSCALE_URL}" "${_tsnx_archive}"
        EXPECTED_HASH SHA256=${EQX_TAILSCALE_SHA256} STATUS _tsnx_status)
    list(GET _tsnx_status 0 _tsnx_code)
    if (NOT _tsnx_code EQUAL 0)
        message(FATAL_ERROR "tailscale-nx: cannot get ${EQX_TAILSCALE_URL}: ${_tsnx_status}")
    endif ()
    file(ARCHIVE_EXTRACT INPUT "${_tsnx_archive}" DESTINATION "${_tsnx_root}")
endif ()

string(TIMESTAMP _tsnx_build_unix "%s" UTC)
target_sources(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/app/src/tailscale/tailscale.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/app/src/tailscale/sockets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/qrcodegen/qrcodegen.cpp)
# The engine's headers read a thread_local of the library: through libnx's
# thread pointer, as the library does (Equinox builds without -mtp=soft).
set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/app/src/tailscale/tailscale.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/app/src/tailscale/sockets.cpp
    PROPERTIES COMPILE_OPTIONS "-mtp=soft")
target_include_directories(${PROJECT_NAME} PRIVATE "${_tsnx_dir}/include" ${CMAKE_CURRENT_SOURCE_DIR}/extern/qrcodegen)
target_compile_definitions(${PROJECT_NAME} PRIVATE EQX_TAILSCALE TSNX_BUILD_UNIX=${_tsnx_build_unix})
target_link_libraries(${PROJECT_NAME} PRIVATE "${_tsnx_dir}/lib/libtsnx_embed.a")
foreach (_call socket close connect bind listen accept send sendto sendmsg recv recvfrom recvmsg
         poll select shutdown getsockname getpeername getsockopt setsockopt read write fcntl ioctl
         getaddrinfo freeaddrinfo)
    target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--wrap=${_call}")
endforeach ()
