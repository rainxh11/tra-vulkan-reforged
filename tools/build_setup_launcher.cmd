@echo off
setlocal
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 exit /b %errorlevel%
clang-cl --target=i686-pc-windows-msvc /nologo /std:c++17 /O1 /EHsc /MT tools/setup_launcher.cpp /Foanalysis/.toolchain/setup-launcher.obj /Feoutput/release/setup_launcher.exe -fuse-ld=lld /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" user32.lib
