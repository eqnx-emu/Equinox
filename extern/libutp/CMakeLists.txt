# libutp, BitTorrent's uTP (BEP 29): C++ behind the C API in utp.h. The torrent engine
# (app/src/torrent/core) dials over it when TCP does not connect. Built the way PiPEnx builds
# it; NDEBUG turns its asserts off so a bad packet never aborts the app.
add_library(libutp STATIC
    utp_internal.cpp
    utp_utils.cpp
    utp_hash.cpp
    utp_callbacks.cpp
    utp_api.cpp
    utp_packedsockaddr.cpp)
target_include_directories(libutp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if (WIN32)
    target_compile_definitions(libutp PRIVATE WIN32 NDEBUG)
    target_link_libraries(libutp PUBLIC ws2_32)
else ()
    target_compile_definitions(libutp PRIVATE POSIX NDEBUG)
endif ()
target_compile_options(libutp PRIVATE -fpermissive -fno-exceptions -fno-rtti -Wno-sign-compare)
