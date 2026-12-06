add_executable(wsm_provision_space_tests provision_space_tests.cpp)
target_link_libraries(wsm_provision_space_tests PRIVATE wsm-appman)
add_test(NAME wsm_provision_space_tests COMMAND wsm_provision_space_tests)

add_executable(wsm_core_tests wsm_core_tests.cpp)
add_executable(wsm_qemu_log_tail_tests qemu_log_tail_tests.cpp)
target_link_libraries(wsm_qemu_log_tail_tests PRIVATE wsm-core)
add_test(NAME wsm_qemu_log_tail_tests COMMAND wsm_qemu_log_tail_tests)

target_link_libraries(wsm_core_tests PRIVATE
    wsm-core
    wsm-compositor
    wsm-services
    wsm-appman
)

add_executable(wsm_guest_activity_tests guest_activity_tests.cpp)
target_link_libraries(wsm_guest_activity_tests PRIVATE wsm-appman)
add_test(NAME wsm_guest_activity_tests COMMAND wsm_guest_activity_tests)

add_test(NAME wsm_core_tests COMMAND wsm_core_tests)

add_executable(wsm_provision_recovery_checks provision_recovery_checks.cpp)
target_include_directories(wsm_provision_recovery_checks PRIVATE
    "${PROJECT_SOURCE_DIR}/src/wsm-runtime/include")
add_test(NAME wsm_partial_install_probe
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/check_partial_install.sh"
            "$<TARGET_FILE:wsm_provision_recovery_checks>")
