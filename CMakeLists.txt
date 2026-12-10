cmake_minimum_required(VERSION 3.20)
project(Brimstone LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Place BrimstoneActivator.exe, BrimstoneBot.exe, and web/ in the same output folder.
set(BRIMSTONE_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${BRIMSTONE_OUTPUT_DIR}")
foreach(CONFIG_TYPE Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${CONFIG_TYPE}" CONFIG_UPPER)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${CONFIG_UPPER} "${BRIMSTONE_OUTPUT_DIR}")
endforeach()

add_subdirectory(launcher)
add_subdirectory(bot)
