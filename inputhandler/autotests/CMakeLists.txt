# SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
# SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

find_package(Wayland REQUIRED COMPONENTS Server)
find_program(DBUS_RUN_SESSION dbus-run-session REQUIRED)
add_executable(devicewatchertest
    devicewatchertest.cpp ../applicationlaunch.cpp ../devicewatcher.cpp ../windowfocustracker.cpp
    ../focussuppressionpolicy.cpp ../processidentity.cpp
)
set(window_management_protocol ${PLASMA_WAYLAND_PROTOCOLS_DIR}/plasma-window-management.xml)
set(window_management_server_header ${CMAKE_CURRENT_BINARY_DIR}/window-management-server.h)
add_custom_command(OUTPUT ${window_management_server_header}
    COMMAND Wayland::Scanner server-header ${window_management_protocol} ${window_management_server_header}
    DEPENDS ${window_management_protocol}
    VERBATIM
)
target_sources(devicewatchertest PRIVATE ${window_management_server_header})
qt_generate_wayland_protocol_client_sources(devicewatchertest PRIVATE_CODE FILES ${window_management_protocol})
target_link_libraries(devicewatchertest PRIVATE Qt::Test Qt::DBus KF6::Service KF6::KIOCore Wayland::Client Wayland::Server)
add_test(NAME devicewatchertest COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:devicewatchertest>)

set_tests_properties(devicewatchertest PROPERTIES TIMEOUT 45)
