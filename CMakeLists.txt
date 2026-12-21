
cmake_minimum_required(VERSION 3.20)

project(TrafficMonitorFileSearch LANGUAGES CXX)

if(NOT DEFINED TRAFFICMONITOR_SOURCE_DIR)
    message(FATAL_ERROR
        "TRAFFICMONITOR_SOURCE_DIR must point to a TrafficMonitor source checkout.")
endif()

add_library(FileSearchPlugin SHARED
    src/plugin.cpp
)

target_compile_features(FileSearchPlugin PRIVATE cxx_std_17)

target_include_directories(FileSearchPlugin PRIVATE
    "${TRAFFICMONITOR_SOURCE_DIR}/include"
)

target_compile_definitions(FileSearchPlugin PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_link_libraries(FileSearchPlugin PRIVATE
    comctl32
    shell32
    shlwapi
    ole32
)

set_target_properties(FileSearchPlugin PROPERTIES
    OUTPUT_NAME "FileSearchPlugin"
    PREFIX ""
)
