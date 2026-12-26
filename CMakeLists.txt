cmake_minimum_required(VERSION 3.21)
project(keydebounce VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBEVDEV REQUIRED IMPORTED_TARGET libevdev)

add_library(debounce_core STATIC src/debounce.c src/debounce.h)
target_include_directories(debounce_core PUBLIC src)
target_link_libraries(debounce_core PUBLIC PkgConfig::LIBEVDEV)
target_compile_options(debounce_core PUBLIC -Wall -Wextra -Werror)

add_executable(keydebounce src/main.c)
target_link_libraries(keydebounce PRIVATE debounce_core PkgConfig::LIBEVDEV)

enable_testing()
add_executable(test_debounce tests/test_debounce.c)
target_link_libraries(test_debounce PRIVATE debounce_core)
add_test(NAME test_debounce COMMAND test_debounce)

include(GNUInstallDirs)
install(TARGETS keydebounce RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES config/keydebounce.conf DESTINATION /etc/keydebounce)
install(FILES config/local-overrides.quirks DESTINATION /etc/libinput)
install(FILES config/99-keydebounce.rules DESTINATION /etc/udev/rules.d)
install(FILES systemd/keydebounce.service DESTINATION /etc/systemd/system)
