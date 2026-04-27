cmake_minimum_required(VERSION 3.20)
project(greenbench VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(greenbench-core
    core/src/co2.cpp
)

target_include_directories(greenbench-core
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/core/include
)

add_executable(greenbench-cli
    cli/src/main.cpp
)

target_link_libraries(greenbench-cli PRIVATE greenbench-core)

add_executable(greenbench-daemon
    daemon/src/main.cpp
    daemon/src/linux_proc_collector.cpp
)

target_link_libraries(greenbench-daemon PRIVATE greenbench-core)

target_include_directories(greenbench-daemon
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/daemon/include
)

add_executable(greenbench-benchmark
    benchmark/src/main.cpp
    daemon/src/linux_proc_collector.cpp
)

target_link_libraries(greenbench-benchmark PRIVATE greenbench-core)

target_include_directories(greenbench-benchmark
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/daemon/include
)