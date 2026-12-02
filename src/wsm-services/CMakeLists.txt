find_package(PkgConfig REQUIRED)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(PULSE_SIMPLE REQUIRED IMPORTED_TARGET libpulse-simple)

set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/wayland-gen")
file(MAKE_DIRECTORY "${GEN_DIR}")
set(EXT_DC_XML "/usr/share/wayland-protocols/staging/ext-data-control/ext-data-control-v1.xml")

add_custom_command(
    OUTPUT "${GEN_DIR}/ext-data-control-v1-client-protocol.h" "${GEN_DIR}/ext-data-control-v1-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${EXT_DC_XML}" "${GEN_DIR}/ext-data-control-v1-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${EXT_DC_XML}" "${GEN_DIR}/ext-data-control-v1-protocol.c"
    DEPENDS "${EXT_DC_XML}"
    VERBATIM
)

add_library(wsm-services STATIC
    src/services.cpp
    "${GEN_DIR}/ext-data-control-v1-protocol.c"
    "${GEN_DIR}/ext-data-control-v1-client-protocol.h"
)

target_include_directories(wsm-services PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(wsm-services PRIVATE
    "${GEN_DIR}"
)

target_link_libraries(wsm-services PUBLIC
    wsm-proto
    wsm-core
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::PULSE_SIMPLE
    Threads::Threads
)
