cmake_minimum_required(VERSION 3.30)
project(GCK LANGUAGES C CXX)

option(GCK_ENABLE_MCP "Enable frame capture over MCP in Debug builds" OFF)

if(NOT WIN32)
    message(FATAL_ERROR "GCK requires Windows.")
endif()

add_subdirectory(deps)
add_subdirectory(src/tools/cooker)
add_subdirectory(src/engine)
