# plugin_load_check on its own, without the game or its lift:
#   cmake -S port/plugin/tests -B <build> -G Ninja && cmake --build <build> --target plugin_load_check_run
cmake_minimum_required(VERSION 3.20)
project(plugin_load_check LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include("${CMAKE_CURRENT_LIST_DIR}/../dobby.cmake")
if(NOT DES_PLUGINS_HOOKS)
    message(FATAL_ERROR "plugin_load_check needs Dobby: Windows or Linux on x86-64")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/plugin_load_check.cmake")
