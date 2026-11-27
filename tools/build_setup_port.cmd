@echo off
setlocal
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 exit /b %errorlevel%
clang-cl --target=i686-pc-windows-msvc /std:c++20 /O2 /EHsc /MT /LD -Wno-deprecated-literal-operator tools/tra_portable.cpp /Foanalysis/.toolchain/setup-tra_portable.obj /Feanalysis/.toolchain/setup-tra_port.dll -fuse-ld=lld /link user32.lib gdi32.lib comctl32.lib gdiplus.lib ole32.lib shell32.lib
