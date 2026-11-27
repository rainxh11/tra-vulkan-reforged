@echo off
setlocal
cd /d "%~dp0"
set "TRA_REPO=%CD%"
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
if "%~1"=="" (
  echo Usage: build.cmd path-to-original-tra.exe
  exit /b 1
)
set "TRA_ORIGINAL=%~f1"
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "TRA_VS=%%i"
if not defined TRA_VS exit /b 1
call "%TRA_VS%\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 exit /b 1
cmake -S . -B build/x86 -G Ninja -DCMAKE_C_FLAGS=--target=i686-pc-windows-msvc -DCMAKE_CXX_FLAGS=--target=i686-pc-windows-msvc -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl
if errorlevel 1 exit /b 1
cmake --build build/x86 --parallel 6
if errorlevel 1 exit /b 1
python -m mesonbuild.mesonmain setup build/dxvk vendor/dxvk --cross-file tools/dxvk-x86.ini --buildtype=release -Denable_dxgi=false -Denable_d3d8=false -Denable_d3d10=false -Denable_d3d11=false
if errorlevel 1 exit /b 1
python -m mesonbuild.mesonmain compile -C build/dxvk -j 6
if errorlevel 1 exit /b 1
copy /y build\dxvk\src\d3d9\d3d9.dll dist\d3d9_dxvk.dll >nul
cmake -S vendor/spdlog -B build/spdlog -G Ninja -DCMAKE_CXX_FLAGS="--target=i686-pc-windows-msvc /EHsc" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="%CD%/build/deps" -DCMAKE_CXX_COMPILER=clang-cl -DSPDLOG_BUILD_TESTS=OFF
if errorlevel 1 exit /b 1
cmake --build build/spdlog --target install --parallel 6
if errorlevel 1 exit /b 1
cmake -S vendor/radeonrays -B build/radeon -G Ninja -DCMAKE_CXX_FLAGS="--target=i686-pc-windows-msvc /EHsc" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_PREFIX_PATH="%CD%/build/deps" -DVulkan_LIBRARY="%VULKAN_SDK%/Lib32/vulkan-1.lib" -DENABLE_VULKAN=ON -DEMBEDDED_KERNELS=ON -DENABLE_TESTING=OFF -DTRA_RADEON_BRIDGE="%CD%/tools/tra_rt/tra_radeon_bridge.cpp"
if errorlevel 1 exit /b 1
cmake --build build/radeon --target radeonrays --parallel 6
if errorlevel 1 exit /b 1
copy /y build\radeon\bin\radeonrays.dll dist\radeonrays.dll >nul
call "%TRA_VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cmake -S . -B build/x64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DTRA_WORKER_ONLY=ON
if errorlevel 1 exit /b 1
cmake --build build/x64 --parallel 6
if errorlevel 1 exit /b 1
python tools/build_game_exe.py "%TRA_ORIGINAL%" dist/tra.exe
if errorlevel 1 exit /b 1
python tools/package_binaries.py
exit /b %errorlevel%
