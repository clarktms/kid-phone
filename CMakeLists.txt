cmake_minimum_required(VERSION 3.16.0)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# ESP-IDF stamps this into the app image. The setup page, Improv, and the
# settings backup all report that stamp, so it has to match APP_VERSION.
file(READ "${CMAKE_CURRENT_LIST_DIR}/src/app_config.h" _app_config_h)
if(NOT _app_config_h MATCHES "#define APP_VERSION[ \t]+\"([^\"]+)\"")
    message(FATAL_ERROR "APP_VERSION was not found in src/app_config.h")
endif()
set(PROJECT_VER "${CMAKE_MATCH_1}")
project(kid_phone)
