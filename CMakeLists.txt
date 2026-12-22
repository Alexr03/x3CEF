cmake_minimum_required(VERSION 3.24)
project(x3cef VERSION 0.1.0 LANGUAGES CXX)

set(CEF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../_ext_libs/cef/x" CACHE PATH "CEF's binary distribution, unpacked (156.0.35, windows64 minimal)")
set(USE_SANDBOX ON CACHE BOOL "" FORCE)
set(CEF_RUNTIME_LIBRARY_FLAG "/MT" CACHE STRING "" FORCE)
list(APPEND CMAKE_MODULE_PATH "${CEF_ROOT}/cmake")
find_package(CEF REQUIRED)
add_subdirectory("${CEF_LIBCEF_DLL_WRAPPER_PATH}" libcef_dll_wrapper EXCLUDE_FROM_ALL)

# Laid out as in the mods folder: x3CEF.dll, and in x3CEF\ the browser with Chromium's files and the page.
set(stage "${CMAKE_BINARY_DIR}/mods")

add_library(x3cef SHARED src/core.cpp src/draw.cpp src/input.cpp src/screens.cpp)
target_compile_features(x3cef PRIVATE cxx_std_20)
target_include_directories(x3cef PRIVATE include vendor)
target_compile_options(x3cef PRIVATE /W4 /permissive- /utf-8)
target_compile_definitions(x3cef PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX UNICODE _UNICODE X3CEF_VERSION="${PROJECT_VERSION}")
target_link_libraries(x3cef PRIVATE user32 gdi32 d3d12 dxgi d3dcompiler psapi)
set_target_properties(x3cef PROPERTIES OUTPUT_NAME "x3CEF" MSVC_RUNTIME_LIBRARY MultiThreaded RUNTIME_OUTPUT_DIRECTORY "${stage}$<0:>")

add_logical_target(libcef_lib "${CEF_LIB_DEBUG}" "${CEF_LIB_RELEASE}")
add_library(x3cef-browser SHARED src/browser.cpp)
SET_LIBRARY_TARGET_PROPERTIES(x3cef-browser)
target_compile_features(x3cef-browser PRIVATE cxx_std_20)
target_compile_definitions(x3cef-browser PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(x3cef-browser PRIVATE libcef_lib libcef_dll_wrapper d3d11 dxgi ${CEF_STANDARD_LIBS})
set_target_properties(x3cef-browser PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${stage}/x3CEF$<0:>")
# CEF's bootstrap.exe, under our name, sets up the sandbox and runs the DLL of the same name. Of Chromium's
# own texts only the English are kept: pages bring their own, in any language.
add_custom_command(TARGET x3cef-browser POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_BINARY_DIR_RELEASE}/bootstrap.exe" "${stage}/x3CEF/x3cef-browser.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_RESOURCE_DIR}/chrome_100_percent.pak" "${CEF_RESOURCE_DIR}/chrome_200_percent.pak" "${CEF_RESOURCE_DIR}/resources.pak"
        "${CEF_RESOURCE_DIR}/icudtl.dat" "${CEF_BINARY_DIR_RELEASE}/libcef.dll" "${CEF_BINARY_DIR_RELEASE}/chrome_elf.dll" "${CEF_BINARY_DIR_RELEASE}/d3dcompiler_47.dll"
        "${CEF_BINARY_DIR_RELEASE}/v8_context_snapshot.bin" "${CEF_ROOT}/LICENSE.txt" "${CEF_ROOT}/CREDITS.html" "${stage}/x3CEF"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}/x3CEF/locales"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CEF_RESOURCE_DIR}/locales/en-US.pak" "${stage}/x3CEF/locales"
    COMMAND_EXPAND_LISTS)

add_library(x3cef-hello SHARED examples/hello/hello.cpp)
target_compile_features(x3cef-hello PRIVATE cxx_std_20)
target_include_directories(x3cef-hello PRIVATE include)
target_compile_options(x3cef-hello PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(x3cef-hello PRIVATE user32)
set_target_properties(x3cef-hello PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/example$<0:>")
add_custom_command(TARGET x3cef-hello POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/examples/hello/x3cef-hello-ui" "${CMAKE_BINARY_DIR}/example/x3cef-hello-ui")

# Research, by name only: cmake --build build --config Release --target x3cef-screentest
add_library(x3cef-screentest SHARED EXCLUDE_FROM_ALL research/screentest/screentest.cpp)
target_compile_features(x3cef-screentest PRIVATE cxx_std_20)
target_include_directories(x3cef-screentest PRIVATE include vendor)
target_compile_options(x3cef-screentest PRIVATE /W4 /permissive- /utf-8)
target_compile_definitions(x3cef-screentest PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
set_target_properties(x3cef-screentest PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/screentest$<0:>")
add_custom_command(TARGET x3cef-screentest POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/research/screentest/x3cef-screentest-ui" "${CMAKE_BINARY_DIR}/screentest/x3cef-screentest-ui")

# The whole path without the game, in a window of the tests' own that is never shown.
enable_testing()
add_executable(x3cef_test tests/x3cef_test.cpp)
add_dependencies(x3cef_test x3cef x3cef-browser x3cef-hello)
target_compile_features(x3cef_test PRIVATE cxx_std_20)
target_include_directories(x3cef_test PRIVATE include vendor)
target_compile_options(x3cef_test PRIVATE /W4 /permissive- /utf-8)
target_compile_definitions(x3cef_test PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX UNICODE _UNICODE)
target_link_libraries(x3cef_test PRIVATE user32 d3d12 dxgi ws2_32 iphlpapi advapi32)
set_target_properties(x3cef_test PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}$<0:>")
add_custom_command(TARGET x3cef_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/tests/tester-ui" "${CMAKE_BINARY_DIR}/tester-ui"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/tests/other-ui" "${CMAKE_BINARY_DIR}/other-ui"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/tests/screen-ui" "${CMAKE_BINARY_DIR}/screen-ui"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pictures-ui" "${CMAKE_BINARY_DIR}/pictures-ui"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tests/outside.txt" "${CMAKE_BINARY_DIR}")
foreach(mode sdr hdr10 api tools example screens)
    add_test(NAME ${mode} COMMAND x3cef_test ${mode})
endforeach()
set_tests_properties(sdr hdr10 api tools example screens PROPERTIES RUN_SERIAL TRUE TIMEOUT 90) # they share one browser profile
