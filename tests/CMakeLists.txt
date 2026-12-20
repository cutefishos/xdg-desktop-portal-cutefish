find_package(GTest REQUIRED)
find_program(DBUS_RUN_SESSION dbus-run-session REQUIRED)

# The stand-in compositor of the RemoteDesktop tests serves the computer control
# protocol; the client side and the interface tables are already in portal-core.
set(ControlServerHeader ${CMAKE_CURRENT_BINARY_DIR}/cutefish-computer-control-v1-server-protocol.h)
add_custom_command(OUTPUT ${ControlServerHeader}
    COMMAND ${WAYLAND_SCANNER} server-header ${PROJECT_SOURCE_DIR}/protocols/cutefish-computer-control-v1.xml
            ${ControlServerHeader}
    DEPENDS ${PROJECT_SOURCE_DIR}/protocols/cutefish-computer-control-v1.xml)

add_executable(portal-test portal_test.cpp appchooser_test.cpp remotedesktop_test.cpp waylandcapture_test.cpp
               portaltest.h ${ControlServerHeader})
target_include_directories(portal-test PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
pkg_check_modules(WaylandServer REQUIRED IMPORTED_TARGET wayland-server)
target_link_libraries(portal-test PRIVATE portal-core GTest::gtest PkgConfig::WaylandServer)
target_compile_definitions(portal-test PRIVATE
    PORTAL_EXECUTABLE="$<TARGET_FILE:xdg-desktop-portal-cutefish>"
    PORTAL_DATA_DIR="${PROJECT_SOURCE_DIR}/data"
)
add_dependencies(portal-test xdg-desktop-portal-cutefish)

add_test(NAME portal
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_session.sh ${DBUS_RUN_SESSION} $<TARGET_FILE:portal-test>)
set_tests_properties(portal PROPERTIES TIMEOUT 120)
