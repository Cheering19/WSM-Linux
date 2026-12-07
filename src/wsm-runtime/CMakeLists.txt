find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
pkg_check_modules(GTK_VNC REQUIRED IMPORTED_TARGET gtk-vnc-2.0)
pkg_check_modules(WEBKIT2GTK REQUIRED IMPORTED_TARGET webkit2gtk-4.1)

add_library(wsm-appman STATIC
    src/app_registry.cpp
    src/guest_bridge.cpp
    src/shell_integration.cpp
    src/provisioner.cpp
    src/runtime_host.cpp
    src/window_streamer.cpp
    src/app_installer.cpp
    src/webdav_server.cpp
    src/uninstaller.cpp
)
target_include_directories(wsm-appman PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(wsm-appman PUBLIC
    wsm-core
    wsm-compositor
    wsm-services
    Threads::Threads
)

add_executable(wsml src/wsm_cli.cpp)
target_link_libraries(wsml PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
)

add_executable(wsmld src/wsmd.cpp)
target_link_libraries(wsmld PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
)

add_executable(wsml-manager src/wsm_manager_launcher.cpp)
target_link_libraries(wsml-manager PRIVATE
    wsm-core
    PkgConfig::GTK3
    PkgConfig::WEBKIT2GTK
    Threads::Threads
)

add_executable(wsmllaunch src/wsm_app_launcher.cpp)
target_link_libraries(wsmllaunch PRIVATE
    wsm-core
    PkgConfig::GTK3
    PkgConfig::GTK_VNC
    Threads::Threads
)
