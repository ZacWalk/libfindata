cmake_minimum_required(VERSION 3.21)

project(libfindata VERSION 0.2.0 LANGUAGES C)

# Financial-data acquisition in C17: SEC EDGAR filings, inline XBRL and companyfacts, FRED/ALFRED observations and
# CFTC/FINRA positioning, read by one JSON/CSV parser and fetched through a transport the caller provides. The library,
# findata (libfindata::findata, its headers in include/ beside dd.h), makes no system call and takes its memory only from
# its callers. findata_os (libfindata::findata_os) fills its host tables from the operating system - WinHTTP from the
# Windows SDK, or the system's libcurl elsewhere - and reads files; findata_cli is the example CLI over both.
# Applications store what it acquires, and choose the CRT.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# dd's C settings, the same script in every repository: dd_c_target(target) on every first-party C target.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake")

# Only when built directly; a consumer that adds libfindata does not want its tests, nor a C++ compiler for the header
# checks.
if(PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD)
    include(CTest)
endif()
option(FG_BUILD_OS "Build the native transport, file helpers, and example CLI" ON)
set(FG_TESTS OFF)
if((PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD) AND BUILD_TESTING)
    if(FG_BUILD_OS)
        set(FG_TESTS ON)
        enable_language(CXX)
    else()
        message(STATUS "libfindata: the test suites require FG_BUILD_OS=ON")
    endif()
endif()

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
        foreach(_findata_lang IN ITEMS C CXX)
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${_findata_lang}_FLAGS_DEBUG "${CMAKE_${_findata_lang}_FLAGS_DEBUG}")
        endforeach()
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

# The library: no system call, no allocator of its own, no network library.
add_library(findata STATIC
    include/dd.h
    include/fg.h
    include/fg_data.h
    include/fg_sec.h
    include/fg_source_utils.h
    include/fg_sources.h
    src/fg_base.c
    src/fg_base.h
    src/fg_core.c
    src/fg_data.c
    src/fg_fred.c
    src/fg_html.c
    src/fg_positioning.c
    src/fg_sec.c
    src/fg_sec_internal.h
    src/fg_source_utils.c
    src/fg_xbrl.c
)
add_library(libfindata::findata ALIAS findata)
dd_c_target(findata)
# dd.h is in include/, beside fg.h, and on the public path with it.
target_include_directories(findata PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(findata PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(NOT MSVC)
    target_link_libraries(findata PUBLIC m)
endif()

if(FG_BUILD_OS)
    # The operating system's side: the transport, the clock and file reads. Each platform's files are fenced.
    if(WIN32)
        add_library(findata_os STATIC include/fg_os.h src/fg_os_internal.h src/fg_os_env.c src/fg_os_win.c)
        target_link_libraries(findata_os PRIVATE winhttp)
    else()
        find_package(CURL REQUIRED)
        find_package(Threads REQUIRED)
        add_library(findata_os STATIC include/fg_os.h src/fg_os_internal.h src/fg_os_env.c src/fg_os_posix.c
            src/fg_os_curl.c)
        target_link_libraries(findata_os PRIVATE CURL::libcurl Threads::Threads)
    endif()
    add_library(libfindata::findata_os ALIAS findata_os)
    dd_c_target(findata_os)
    target_link_libraries(findata_os PUBLIC findata)
    target_include_directories(findata_os PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

    # The example CLI: its allocator is in fg_cli_host.c; the Windows entry converts UTF-16 arguments and environment.
    if(WIN32)
        set(_findata_cli_main src/fg_cli_main_win.c)
    else()
        set(_findata_cli_main src/fg_cli_main_posix.c)
    endif()
    add_executable(findata_cli src/fg_cli.c src/fg_cli.h src/fg_cli_host.c ${_findata_cli_main})
    # Keep the findata command without colliding with the core's findata.lib on Windows.
    set_target_properties(findata_cli PROPERTIES OUTPUT_NAME findata ARCHIVE_OUTPUT_NAME findata_cli)
    dd_c_target(findata_cli)
    target_link_libraries(findata_cli PRIVATE findata findata_os)
    if(MINGW)
        target_link_options(findata_cli PRIVATE -municode)
    endif()
    if(NOT PROJECT_IS_TOP_LEVEL AND NOT DD_WORKSPACE_BUILD)
        set_target_properties(findata_cli PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
endif()

if(FG_TESTS)
    # One C program on tests/dd_test.h, every suite in it, the CLI's commands compiled in. None reaches a provider: the
    # synthetic fixtures in tests/fixtures answer every request through a replay transport, or a listener on the
    # loopback address does.
    add_executable(findata_tests
        src/fg_cli.c
        src/fg_cli.h
        tests/cli_tests.c
        tests/core_tests.c
        tests/data_tests.c
        tests/dd_test.h
        tests/fg_test.c
        tests/fg_test.h
        tests/findata_tests_main.c
        tests/os_tests.c
        tests/sec_tests.c
        tests/sources_tests.c
    )
    dd_c_target(findata_tests)
    target_link_libraries(findata_tests PRIVATE findata findata_os)
    target_include_directories(findata_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/tests")

    # Each suite runs in a folder of its own in the build tree, where the os and cli suites make their files and remove
    # them again, so no two tests share a file however CTest schedules them.
    set(fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    function(findata_add_test name)
        set(directory "${CMAKE_CURRENT_BINARY_DIR}/tests/${name}")
        file(MAKE_DIRECTORY "${directory}")
        add_test(NAME ${name} COMMAND ${ARGN} WORKING_DIRECTORY "${directory}")
        set_tests_properties(${name} PROPERTIES LABELS "findata;headless" TIMEOUT 300)
    endfunction()
    foreach(suite IN ITEMS core data sec sources cli os transport)
        findata_add_test(findata-${suite} findata_tests "${suite}.*" --data "${fixtures}")
    endforeach()
    # The search for a .env from the current directory, run where the fixtures put one.
    add_test(NAME findata-os-cwd COMMAND findata_tests "os.env_current_directory" --data "${fixtures}"
        WORKING_DIRECTORY "${fixtures}/core")
    set_tests_properties(findata-os-cwd PROPERTIES LABELS "findata;headless" TIMEOUT 60)

    add_test(NAME cli_help COMMAND findata_cli --help)
    set_tests_properties(cli_help PROPERTIES PASS_REGULAR_EXPRESSION "fred observations")
    add_test(NAME cli_invalid COMMAND findata_cli invalid-command)
    set_tests_properties(cli_invalid PROPERTIES WILL_FAIL TRUE)
    # The real process, given a file whose UTF-8 path it can receive on Windows only through the wide argv.
    add_test(NAME cli_unicode COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:findata_cli>"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/tests/cli_unicode" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli-unicode.cmake")
    set_tests_properties(cli_help cli_invalid cli_unicode PROPERTIES LABELS "findata;headless" TIMEOUT 120)

    # WinHTTP or libcurl itself, against a listener bound to the loopback address. The listener is a PowerShell 7.4
    # script, so the test is registered where pwsh 7.4 or later is installed; elsewhere transport.native_loopback
    # reports a skip.
    find_program(POWERSHELL_EXECUTABLE NAMES pwsh)
    set(_findata_pwsh_version "")
    if(POWERSHELL_EXECUTABLE)
        execute_process(COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -NonInteractive -Command
            "$PSVersionTable.PSVersion.ToString()"
            OUTPUT_VARIABLE _findata_pwsh_version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(_findata_pwsh_version VERSION_GREATER_EQUAL 7.4)
        add_test(NAME transport_loopback COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile
            -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/transport-loopback.ps1"
            -TestExecutable "$<TARGET_FILE:findata_tests>")
        set_tests_properties(transport_loopback PROPERTIES LABELS "findata;headless" TIMEOUT 90)
    else()
        message(STATUS "libfindata: no pwsh 7.4 or later, so the transport_loopback test is not registered")
    endif()

    # The vendored dd.h and dd_test.h are dd's own (cmake/dd-h.cmake).
    add_test(NAME dd-h COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake)
    set_tests_properties(dd-h PROPERTIES LABELS "findata;headless")

    # dd's allocation-site test (cmake/alloc-sites.cmake, the same script in every repository): no source of the
    # library or of findata_os calls the C runtime's allocator - their callers provide one. The CLI's allocator,
    # fg_cli_host.c, is the one file allowed to.
    add_test(NAME alloc-sites COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR} "-DDIRS=src;include"
        "-DALLOWED=src/fg_cli_host.c" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/alloc-sites.cmake)
    # A scan that finds no files still exits 0, so the output must report that it checked at least one.
    set_tests_properties(alloc-sites PROPERTIES LABELS "findata;headless"
        PASS_REGULAR_EXPRESSION "alloc-sites: [1-9][0-9]* C files checked, none allocates outside the base")

    # Each public header compiled alone, as C and as C++, in a translation unit of its own, so that none leans on what
    # another included before it.
    set(findata_header_checks)
    foreach(header IN ITEMS dd.h fg.h fg_data.h fg_sec.h fg_source_utils.h fg_sources.h fg_os.h)
        string(MAKE_C_IDENTIFIER "${header}" header_check)
        foreach(ext IN ITEMS c cpp)
            set(check "${CMAKE_CURRENT_BINARY_DIR}/header_checks/${header_check}.${ext}")
            file(CONFIGURE OUTPUT "${check}" CONTENT "#include \"${header}\"\n")
            list(APPEND findata_header_checks "${check}")
        endforeach()
    endforeach()
    add_library(findata_header_checks OBJECT ${findata_header_checks})
    target_link_libraries(findata_header_checks PRIVATE libfindata::findata)
    dd_c_target(findata_header_checks)
    # The build compiles them; the test compiles any that changed since.
    add_test(NAME findata-headers COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --config $<CONFIG>
        --target findata_header_checks)
    set_tests_properties(findata-headers PROPERTIES LABELS "findata;headless")

    set(_consumer_generator --build-generator "${CMAKE_GENERATOR}")
    if(CMAKE_GENERATOR_PLATFORM)
        list(APPEND _consumer_generator --build-generator-platform "${CMAKE_GENERATOR_PLATFORM}")
    endif()
    if(CMAKE_GENERATOR_TOOLSET)
        list(APPEND _consumer_generator --build-generator-toolset "${CMAKE_GENERATOR_TOOLSET}")
    endif()
    add_test(NAME findata-core-consumer COMMAND "${CMAKE_CTEST_COMMAND}"
        --build-and-test "${CMAKE_CURRENT_SOURCE_DIR}/tests/core-consumer"
            "${CMAKE_CURRENT_BINARY_DIR}/tests/core-consumer"
        ${_consumer_generator} --build-config "$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Debug>"
        --build-noclean --build-target consumer
        --build-options "-DFINDATA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}" "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
            "-DCMAKE_DISABLE_FIND_PACKAGE_CURL=ON"
        --test-command consumer)
    set_tests_properties(findata-core-consumer PROPERTIES LABELS "findata;headless" TIMEOUT 120)
endif()
