cmake_minimum_required(VERSION 3.30)
project(GCK LANGUAGES C CXX)

option(GCK_ENABLE_MCP "Enable the MCP debug server and 3D scene inspector in Debug builds" OFF)

if(NOT WIN32)
    message(FATAL_ERROR "GCK requires Windows.")
endif()

add_subdirectory(deps)
add_subdirectory(src/tools/cooker)
add_subdirectory(src/engine)

if(PROJECT_IS_TOP_LEVEL AND GCK_ENABLE_MCP)
    add_executable(McpTestHost EXCLUDE_FROM_ALL tests/McpTestHost.cpp)
    target_link_libraries(McpTestHost PRIVATE Engine)
    target_compile_features(McpTestHost PRIVATE cxx_std_20)
    if(NRI_ENABLE_AGILITY_SDK_SUPPORT)
        add_custom_command(TARGET McpTestHost POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "$<TARGET_FILE_DIR:NRI>/${NRI_AGILITY_SDK_DIR}"
                "$<TARGET_FILE_DIR:McpTestHost>/${NRI_AGILITY_SDK_DIR}"
            VERBATIM)
    endif()
endif()
