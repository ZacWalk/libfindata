cmake_minimum_required(VERSION 3.21)
project(findata_core_consumer LANGUAGES C)

include(FetchContent)
set(FG_BUILD_OS OFF)
FetchContent_Declare(libfindata SOURCE_DIR "${FINDATA_SOURCE}")
FetchContent_MakeAvailable(libfindata)
if(TARGET libfindata::findata_os OR TARGET findata_cli OR CMAKE_CXX_COMPILER_LOADED)
    message(FATAL_ERROR "Core-only consumers must not configure the native transport, CLI, or C++")
endif()

add_executable(consumer consumer.c)
target_compile_features(consumer PRIVATE c_std_17)
target_link_libraries(consumer PRIVATE libfindata::findata)
