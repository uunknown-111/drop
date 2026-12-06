@echo off
setlocal
echo === Building Drop (Portable C++20 Win32 + Direct2D + WinHTTP) ===

if not exist build mkdir build
cmake -S . -B build -A x64
if errorlevel 1 (
    echo [ERROR] CMake configure failed. Make sure Visual Studio Build Tools with C++ Desktop workload is installed.
    exit /b 1
)

cmake --build build --config Release
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)

echo.
echo [OK] Build succeeded!
echo Executable: build\Release\Drop.exe
endlocal
