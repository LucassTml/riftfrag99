cmake_minimum_required(VERSION 3.16)
project(riftfrag LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(RF_SOURCES
    src/main.cpp
    src/map_arena.cpp
    src/physics.cpp
    src/bot_ai.cpp
    src/textures.cpp
    src/audio.cpp
    src/net.cpp
    src/renderer.cpp
)

add_executable(riftfrag ${RF_SOURCES})

find_package(SDL2 REQUIRED)
find_package(OpenGL REQUIRED)

target_include_directories(riftfrag PRIVATE ${SDL2_INCLUDE_DIRS} src)

if(WIN32)
    target_link_libraries(riftfrag PRIVATE
        $<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,${SDL2_LIBRARIES}>
        OpenGL::GL
        ws2_32
    )
    if(MSVC)
        target_compile_options(riftfrag PRIVATE /O2 /W3)
    else()
        target_compile_options(riftfrag PRIVATE -O2 -Wall -Wextra)
        target_link_options(riftfrag PRIVATE -mwindows -static-libgcc -static-libstdc++)
    endif()
else()
    target_link_libraries(riftfrag PRIVATE
        $<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,${SDL2_LIBRARIES}>
        OpenGL::GL
        m
    )
    target_compile_options(riftfrag PRIVATE -O2 -Wall -Wextra)
endif()

# Tests need no SDL, window or sound: ctest --test-dir <build>
enable_testing()
find_package(Threads REQUIRED)
foreach(t unit_tests map_tests net_tests soak)
    add_executable(${t} tests/${t}.cpp src/map_arena.cpp src/physics.cpp src/bot_ai.cpp src/net.cpp)
    target_include_directories(${t} PRIVATE src)
    target_link_libraries(${t} PRIVATE Threads::Threads $<$<BOOL:${WIN32}>:ws2_32>)
endforeach()
add_test(NAME unit COMMAND unit_tests)
add_test(NAME maps COMMAND map_tests)
add_test(NAME net COMMAND net_tests)
add_test(NAME soak COMMAND soak -1 20)
