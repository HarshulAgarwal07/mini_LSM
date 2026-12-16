cmake_minimum_required(VERSION 3.20)
project(MiniLSM LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)
set(CRC32C_BUILD_TESTS OFF CACHE BOOL "")
set(CRC32C_BUILD_BENCHMARKS OFF CACHE BOOL "")
set(CRC32C_USE_GLOG OFF CACHE BOOL "")
set(CRC32C_INSTALL OFF CACHE BOOL "")
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_Declare(google_crc32c
    GIT_REPOSITORY https://github.com/google/crc32c.git
    GIT_TAG 02e65f4fd3065d27b2e29324800ca6d04df16126
    GIT_SUBMODULES "")
FetchContent_MakeAvailable(google_crc32c)

add_executable(mini_lsm main.cpp)
add_executable(bench bench.cpp)
foreach(target mini_lsm bench)
    target_link_libraries(${target} PRIVATE crc32c)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endforeach()

# main.cpp uses assert even for calls to Get().
if(MSVC)
    target_compile_options(mini_lsm PRIVATE /UNDEBUG)
else()
    target_compile_options(mini_lsm PRIVATE -UNDEBUG)
endif()
enable_testing()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/integrity")
add_test(NAME integrity COMMAND mini_lsm
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/integrity")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(writable_file_test writable_file_test.cpp)
    target_compile_options(writable_file_test PRIVATE -Wall -Wextra -UNDEBUG)
    target_link_options(writable_file_test PRIVATE
        -Wl,--wrap=write,--wrap=fsync,--wrap=ftruncate,--wrap=lseek)
    add_test(NAME writable_file COMMAND writable_file_test)
    set_tests_properties(writable_file PROPERTIES TIMEOUT 10)
endif()
