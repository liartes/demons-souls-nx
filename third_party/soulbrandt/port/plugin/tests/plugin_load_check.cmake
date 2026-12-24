# plugin_load_check: des_plugins.cpp's loader on its own with Dobby, the real Allow step (ui/src/mods.cpp) and a few
# plugins, on made-up game functions. Included by port/CMakeLists.txt (with Dobby) and by tests/CMakeLists.txt.
#   cmake --build <build> --target plugin_load_check_run
get_filename_component(_pp "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(_pt "${CMAKE_CURRENT_LIST_DIR}")
if(NOT TARGET des_sample_plugin)
    add_library(des_sample_plugin MODULE EXCLUDE_FROM_ALL "${_pp}/plugin/sample/sample_plugin.c")
    set_target_properties(des_sample_plugin PROPERTIES PREFIX "")
endif()
add_library(plugin_check_probe MODULE EXCLUDE_FROM_ALL "${_pt}/probe_plugin.c")
add_library(plugin_check_game MODULE EXCLUDE_FROM_ALL "${_pt}/game_module.c")
add_library(plugin_check_noinit MODULE EXCLUDE_FROM_ALL "${_pt}/probe_plugin.c")
target_compile_definitions(plugin_check_noinit PRIVATE PROBE_NO_INIT=1)
set_target_properties(plugin_check_probe plugin_check_noinit plugin_check_game PROPERTIES PREFIX "")
add_executable(plugin_load_check EXCLUDE_FROM_ALL "${_pt}/plugin_load_check.cpp" "${_pp}/des_plugins.cpp"
    "${_pp}/ui/src/mods.cpp" "${_pp}/ui/src/sha256.cpp" "${_pt}/stub/mods_merge_stub.cpp")
target_include_directories(plugin_load_check BEFORE PRIVATE "${_pt}/stub")
target_include_directories(plugin_load_check PRIVATE "${_pp}" "${_pp}/ui/src")
target_compile_definitions(plugin_load_check PRIVATE DES_PLUGINS_HOOKS=1 PS3_GAME_SPLIT=1 NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(plugin_load_check PRIVATE dobby_static ${CMAKE_DL_LIBS})
# mods.cpp asks program_mods.cpp whether a mod changes the program (the code patch check).
target_sources(plugin_load_check PRIVATE "${_pp}/ui/src/program_mods.cpp")
if(MSVC)
    target_compile_options(plugin_load_check PRIVATE /EHsc)
endif()
add_custom_target(plugin_load_check_run
    COMMAND plugin_load_check $<TARGET_FILE:des_sample_plugin> $<TARGET_FILE:plugin_check_probe>
            $<TARGET_FILE:plugin_check_noinit> $<TARGET_FILE:plugin_check_game>)
add_dependencies(plugin_load_check_run plugin_load_check des_sample_plugin plugin_check_probe plugin_check_noinit
    plugin_check_game)
