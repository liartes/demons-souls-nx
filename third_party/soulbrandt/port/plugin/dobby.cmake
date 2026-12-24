# Dobby, the inline hook library behind native plugins' hooks (des_plugins.cpp, docs/143 section 8), at a pinned
# commit, as a static library: dobby_static. Sets DES_PLUGINS_HOOKS to ON where it builds (Windows and Linux, x86-64),
# else OFF (des_plugins.cpp then loads no plugins).
#
# Its assembly (DobbyInstrument's closure trampolines) is not built: it is GAS, which clang-cl doesn't assemble, and
# its CMake assembles every architecture's files, so an x86-64 Linux build fails on the arm64 ones.
# dobby_closure_stubs.cc stands in for them; DobbyHook never calls them. On Windows its own Windows files predate the
# rest of it and don't compile: dobby_windows/ has this project's versions of the three files (tested: hook, call,
# unhook on Windows x64). Its Linux process runtime and code patch don't compile either: dobby_linux/ has ours.
# Its symbol resolver is off: plugins find functions through the lift's table, and it carries Apple's headers.
include(FetchContent)

set(DES_PLUGINS_HOOKS OFF)
if((WIN32 OR (UNIX AND NOT APPLE)) AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
    set(Plugin.SymbolResolver OFF CACHE BOOL "" FORCE)
    set(DOBBY_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
    set(DOBBY_BUILD_TEST OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(dobby
      GIT_REPOSITORY https://github.com/jmpews/Dobby.git
      GIT_TAG 5dfc8546954ce3b3198132ab13fddb89ee92cdd7)
    FetchContent_GetProperties(dobby)
    if(NOT dobby_POPULATED)
        FetchContent_Populate(dobby)
        add_subdirectory(${dobby_SOURCE_DIR} ${dobby_BINARY_DIR} EXCLUDE_FROM_ALL)
    endif()
    # (on Windows its shared and static libraries would both be dobby.lib)
    set_target_properties(dobby_static PROPERTIES OUTPUT_NAME dobby_static POSITION_INDEPENDENT_CODE ON)
    get_target_property(_dobby_src dobby_static SOURCES)
    foreach(_f IN LISTS _dobby_src)
        if(_f MATCHES "[.](asm|S|s)$")
            set_source_files_properties(${_f} TARGET_DIRECTORY dobby_static PROPERTIES HEADER_FILE_ONLY ON)
        endif()
    endforeach()
    target_sources(dobby_static PRIVATE "${CMAKE_CURRENT_LIST_DIR}/dobby_closure_stubs.cc")
    if(WIN32)
        set(_dw "${CMAKE_CURRENT_LIST_DIR}/dobby_windows")
        foreach(_f IN LISTS _dobby_src)
            if(_f MATCHES "(platform-windows|code-patch-tool-windows|Windows/ProcessRuntime)[.]cc$")
                set_source_files_properties(${_f} TARGET_DIRECTORY dobby_static PROPERTIES HEADER_FILE_ONLY ON)
            endif()
            if(_f MATCHES "logging[.]cc$")
                set_source_files_properties(${_f} TARGET_DIRECTORY dobby_static PROPERTIES
                    COMPILE_OPTIONS "/FI${_dw}/dobby_win_compat.h")
            endif()
        endforeach()
        target_sources(dobby_static PRIVATE "${_dw}/platform-windows.cc" "${_dw}/code-patch-tool-windows.cc"
            "${_dw}/ProcessRuntime.cc")
        target_link_libraries(dobby_static PRIVATE psapi)
        target_compile_options(dobby_static PRIVATE -Wno-everything)
    else()
        set(_dl "${CMAKE_CURRENT_LIST_DIR}/dobby_linux")
        foreach(_f IN LISTS _dobby_src)
            if(_f MATCHES "(code-patch-tool-posix|Linux/ProcessRuntime)[.]cc$")
                set_source_files_properties(${_f} TARGET_DIRECTORY dobby_static PROPERTIES HEADER_FILE_ONLY ON)
            endif()
            if(_f MATCHES "logging[.]cc$")   # (it calls gettimeofday without its header)
                set_source_files_properties(${_f} TARGET_DIRECTORY dobby_static PROPERTIES
                    COMPILE_OPTIONS "-include;sys/time.h")
            endif()
        endforeach()
        target_sources(dobby_static PRIVATE "${_dl}/code-patch-tool-posix.cc" "${_dl}/ProcessRuntime.cc")
        target_compile_options(dobby_static PRIVATE -w)
    endif()
    set(DES_PLUGINS_HOOKS ON)
endif()
