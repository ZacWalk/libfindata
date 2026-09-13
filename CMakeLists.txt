cmake_minimum_required(VERSION 3.21)

project(libfindata VERSION 0.1.0 LANGUAGES C)

# Financial-data acquisition in C11: SEC EDGAR filings, inline XBRL and companyfacts, FRED/ALFRED observations and
# CFTC/FINRA positioning, read by one JSON/CSV parser and fetched through an injectable transport - by default WinHTTP
# from the Windows SDK, or the system's libcurl on Linux. The library is findata (libfindata::findata), its headers in
# include/; findata_cli is the example CLI over it. Applications store what it acquires, and choose the CRT.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Release and RelWithDebInfo are compiled for speed with full inlining. CMake's MSVC RelWithDebInfo downgrades
# /O2's implied /Ob2 to /Ob1, which limits inlining to functions marked inline; replace /Ob1 with /Ob2 rather than
# appending (which triggers D9025) for C and C++ before any library is added.
if(MSVC)
    foreach(_findata_lang IN ITEMS C CXX)
        if(DEFINED CMAKE_${_findata_lang}_FLAGS_RELWITHDEBINFO)
            string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
                CMAKE_${_findata_lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${_findata_lang}_FLAGS_RELWITHDEBINFO}")
        endif()
    endforeach()
endif()

# cmake/dd-dependencies.json pins nothing: the transports are the Windows SDK's WinHTTP and the system's libcurl, found
# below. The loader is the one every repository here uses, so a pin added there builds as it does elsewhere.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
dd_load_dependencies("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")

# The windows-asan and linux-asan presets (dd asan): Debug with AddressSanitizer - and with GCC, fatal
# UndefinedBehaviorSanitizer too - over every target here. MSVC's run-time checks (/RTC) cannot be combined with ASan.
option(FG_SANITIZE "Build with AddressSanitizer (and fatal UBSan with GCC)" OFF)
if(FG_SANITIZE)
    if(MSVC)
        string(REGEX REPLACE "/RTC[1su]+" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

# Warnings are /W4 with MSVC and -Wall -Wextra -Wpedantic with GCC, and every target here builds without one. They are
# this project's own: a consumer's targets keep theirs.
function(findata_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(findata STATIC
    include/fg.h
    include/fg_data.h
    include/fg_sec.h
    include/fg_source_utils.h
    include/fg_sources.h
    src/fg_core.c
    src/fg_data.c
    src/fg_fred.c
    src/fg_html.c
    src/fg_positioning.c
    src/fg_sec.c
    src/fg_sec_internal.h
    src/fg_sources_internal.c
    src/fg_sources_internal.h
    src/fg_transport.c
    src/fg_xbrl.c
)
add_library(libfindata::findata ALIAS findata)
target_include_directories(findata PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
findata_options(findata)
# The library and the CLI call the C library's portable functions, not MSVC's _s variants.
if(MSVC)
    target_compile_definitions(findata PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
if(WIN32)
    target_link_libraries(findata PRIVATE winhttp)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(findata PRIVATE CURL::libcurl)
endif()
if(NOT MSVC)
    target_link_libraries(findata PUBLIC m)
endif()

# The example CLI, findata: each source's acquisition and the local conversions, written as JSON, JSONL or Markdown.
add_executable(findata_cli src/main.c src/fg_cli.c)
set_target_properties(findata_cli PROPERTIES OUTPUT_NAME findata)
target_link_libraries(findata_cli PRIVATE findata)
findata_options(findata_cli)
if(MSVC)
    target_compile_definitions(findata_cli PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
if(MINGW)
    target_link_options(findata_cli PRIVATE -municode)
endif()
# A consumer that adds this project builds the CLI only if it asks for it.
if(NOT PROJECT_IS_TOP_LEVEL)
    set_target_properties(findata_cli PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

# Only when built directly; a consumer that adds libfindata does not want its tests.
if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
endif()
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    # Each suite is a C program of CHECKs that says what passed. None reaches a provider: the synthetic fixtures in
    # tests/fixtures answer every request through an injected transport, or a listener on the loopback address does.
    add_executable(test_data tests/test.h tests/test_data.c)
    add_executable(test_transport tests/test.h tests/test_transport.c)
    add_executable(test_sec tests/test.h tests/test_sec.c)
    add_executable(test_sources tests/test.h tests/test_sources.c)
    # The CLI's runner, given its arguments and the fixture transport in-process.
    add_executable(test_cli tests/test.h tests/test_cli.c src/fg_cli.c)
    foreach(test_target IN ITEMS test_data test_transport test_sec test_sources test_cli)
        target_link_libraries(${test_target} PRIVATE findata)
        findata_options(${test_target})
    endforeach()
    if(MSVC)
        target_compile_definitions(test_cli PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()

    set(fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME data COMMAND test_data "${fixtures}/core")
    add_test(NAME transport COMMAND test_transport)
    add_test(NAME sec COMMAND test_sec "${fixtures}/sec")
    add_test(NAME sources COMMAND test_sources "${fixtures}/sources")
    add_test(NAME cli_fixtures COMMAND test_cli "${fixtures}")
    add_test(NAME cli_help COMMAND findata_cli --help)
    set_tests_properties(cli_help PROPERTIES PASS_REGULAR_EXPRESSION "fred observations")
    add_test(NAME cli_invalid COMMAND findata_cli invalid-command)
    set_tests_properties(cli_invalid PROPERTIES WILL_FAIL TRUE)
    # The real process, given a file whose UTF-8 path it can receive on Windows only through the wide argv.
    add_test(NAME cli_unicode COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:findata_cli>"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/tmp" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli-unicode.cmake")
    set_tests_properties(data transport sec sources cli_fixtures cli_help cli_invalid cli_unicode
        PROPERTIES LABELS "findata;headless" TIMEOUT 120)

    # WinHTTP or libcurl itself, against a listener bound to the loopback address. The listener is a PowerShell 7
    # script, so the test is registered where pwsh is installed. It and transport write the same file names.
    find_program(POWERSHELL_EXECUTABLE NAMES pwsh)
    if(POWERSHELL_EXECUTABLE)
        add_test(NAME transport_loopback COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/transport-loopback.ps1"
            -TestExecutable "$<TARGET_FILE:test_transport>")
        set_tests_properties(transport_loopback PROPERTIES LABELS "findata;headless" TIMEOUT 90
            RESOURCE_LOCK transport_files)
    else()
        message(STATUS "libfindata: pwsh not found, so the transport_loopback test is not registered")
    endif()
    set_tests_properties(transport PROPERTIES RESOURCE_LOCK transport_files)
endif()
