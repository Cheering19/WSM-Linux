find_package(PkgConfig REQUIRED)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_CURSOR REQUIRED IMPORTED_TARGET wayland-cursor)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
pkg_check_modules(VULKAN REQUIRED IMPORTED_TARGET vulkan)
pkg_check_modules(LIBPNG REQUIRED IMPORTED_TARGET libpng)

set(WL_PROTO_DIR "/usr/share/wayland-protocols")
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/wayland-gen")
file(MAKE_DIRECTORY "${GEN_DIR}")

function(wsml_wayland_proto xml_path base_name)
    set(hdr "${GEN_DIR}/${base_name}-client-protocol.h")
    set(src "${GEN_DIR}/${base_name}-protocol.c")
    add_custom_command(
        OUTPUT "${hdr}" "${src}"
        COMMAND "${WAYLAND_SCANNER}" client-header "${xml_path}" "${hdr}"
        COMMAND "${WAYLAND_SCANNER}" private-code "${xml_path}" "${src}"
        DEPENDS "${xml_path}"
        VERBATIM
    )
    set(WL_GEN_SRCS ${WL_GEN_SRCS} "${src}" PARENT_SCOPE)
    set(WL_GEN_HDRS ${WL_GEN_HDRS} "${hdr}" PARENT_SCOPE)
endfunction()

wsml_wayland_proto("${WL_PROTO_DIR}/stable/xdg-shell/xdg-shell.xml" "xdg-shell")
wsml_wayland_proto("${WL_PROTO_DIR}/stable/viewporter/viewporter.xml" "viewporter")
wsml_wayland_proto("${WL_PROTO_DIR}/staging/fractional-scale/fractional-scale-v1.xml" "fractional-scale-v1")
wsml_wayland_proto("${WL_PROTO_DIR}/staging/xdg-toplevel-icon/xdg-toplevel-icon-v1.xml" "xdg-toplevel-icon-v1")
wsml_wayland_proto("${WL_PROTO_DIR}/staging/xdg-activation/xdg-activation-v1.xml" "xdg-activation-v1")

add_library(wsm-compositor STATIC
    src/compositor.cpp
    ${WL_GEN_SRCS}
    ${WL_GEN_HDRS}
)

target_include_directories(wsm-compositor PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(wsm-compositor PRIVATE
    "${GEN_DIR}"
)

target_link_libraries(wsm-compositor PUBLIC
    wsm-proto
    wsm-core
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::WAYLAND_CURSOR
    PkgConfig::XKBCOMMON
    PkgConfig::VULKAN
    PkgConfig::LIBPNG
    Threads::Threads
)
