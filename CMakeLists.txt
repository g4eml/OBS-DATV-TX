cmake_minimum_required(VERSION 3.22)
project(datv-tx VERSION 1.5.2 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(OBS REQUIRED IMPORTED_TARGET libobs)
pkg_check_modules(AV REQUIRED IMPORTED_TARGET libavcodec libavutil)
find_library(OBS_FRONTEND NAMES obs-frontend-api REQUIRED)

add_library(datv-tx MODULE src/plugin.cpp src/channels.cpp src/controls_button.cpp src/status_label.cpp src/output.cpp src/dvbs2.cpp src/dvbs.cpp src/tsmux.cpp src/encoder.cpp src/radio.cpp src/dynlib.cpp src/pluto.cpp src/hackrf.cpp src/lime.cpp src/muntjac.cpp src/f5oeo.cpp)
target_compile_options(datv-tx PRIVATE -O3 -Wall -Wextra)
target_link_libraries(datv-tx PRIVATE PkgConfig::OBS PkgConfig::AV ${OBS_FRONTEND} Threads::Threads ${CMAKE_DL_LIBS})
set_target_properties(datv-tx PROPERTIES PREFIX "")

include(GNUInstallDirs)
install(TARGETS datv-tx LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/obs-plugins)

option(BUILD_TESTS "Build the command line modulator test" OFF)
if(BUILD_TESTS)
  add_executable(modtest test/modtest.cpp src/dvbs2.cpp src/dvbs.cpp)
endif()
