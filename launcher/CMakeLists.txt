cmake_minimum_required(VERSION 3.20)
project(BrimstoneActivator LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
    add_executable(BrimstoneActivator WIN32
        src/main.cpp
        src/activator_window.cpp
        src/bot_runner.cpp
        src/config_ini.cpp
        src/discord_client.cpp
    )

    target_compile_definitions(BrimstoneActivator PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    target_link_libraries(BrimstoneActivator PRIVATE
        winhttp
        comctl32
    )

    if(MSVC)
        # Static CRT for zero-dependency deployment on Windows 10 IoT Enterprise LTSC 2021
        set_property(TARGET BrimstoneActivator PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(BrimstoneActivator PRIVATE /W4 /utf-8)
    else()
        # MinGW-w64 static linking + Unicode wWinMain entry
        target_link_options(BrimstoneActivator PRIVATE
            -municode
            -static
            -static-libgcc
            -static-libstdc++
        )
        target_compile_options(BrimstoneActivator PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
