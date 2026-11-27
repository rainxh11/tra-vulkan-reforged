@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 exit /b %errorlevel%
clang-cl --target=i686-pc-windows-msvc /nologo /EHsc /std:c++17 tools/tra_rt/test_material_bvh.cpp /Foanalysis/.toolchain/reflection-bvh-test.obj /Feanalysis/.toolchain/reflection-bvh-test.exe
if errorlevel 1 exit /b %errorlevel%
analysis\.toolchain\reflection-bvh-test.exe
