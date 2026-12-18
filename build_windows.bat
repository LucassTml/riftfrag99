@echo off
setlocal
echo === Building RIFTFRAG '99 V3 for Windows (x64) ===

where g++ >nul 2>nul
if %errorlevel%==0 (
    echo Using MinGW / MSYS2 g++...
    g++ -std=c++20 -O2 -Wall -Wextra -Isrc ^
        src\main.cpp src\map_arena.cpp src\physics.cpp src\bot_ai.cpp ^
        src\textures.cpp src\audio.cpp src\net.cpp src\renderer.cpp ^
        -o riftfrag.exe -lSDL2 -lopengl32 -lws2_32 -static-libgcc -static-libstdc++
    if %errorlevel%==0 (
        echo SUCCESS: Built riftfrag.exe!
        echo Make sure SDL2.dll is in the same folder as riftfrag.exe.
        exit /b 0
    )
)

where cmake >nul 2>nul
if %errorlevel%==0 (
    echo Using CMake...
    cmake -B build_win -DCMAKE_BUILD_TYPE=Release
    cmake --build build_win --config Release
    exit /b %errorlevel%
)

echo ERROR: Install MSYS2 (pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-SDL2) or CMake + Visual Studio + SDL2.
exit /b 1
