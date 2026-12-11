cmake_minimum_required(VERSION 3.20)
project(BrimstoneBot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
    add_executable(BrimstoneBot WIN32
        src/main.cpp
        src/bot_config.cpp
        src/discord_api.cpp
        src/discord_gateway.cpp
        src/http_server.cpp
        src/log_window.cpp
        src/settings_store.cpp
    )

    target_compile_definitions(BrimstoneBot PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    target_link_libraries(BrimstoneBot PRIVATE
        ws2_32
        winhttp
        shell32
        user32
        gdi32
        comctl32
        bcrypt
    )

    if(MSVC)
        set_property(TARGET BrimstoneBot PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(BrimstoneBot PRIVATE /W4 /utf-8)
    else()
        target_link_options(BrimstoneBot PRIVATE
            -municode
            -static
            -static-libgcc
            -static-libstdc++
        )
        target_compile_options(BrimstoneBot PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_custom_command(TARGET BrimstoneBot POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/web"
            "$<TARGET_FILE_DIR:BrimstoneBot>/web"
    )
endif()
