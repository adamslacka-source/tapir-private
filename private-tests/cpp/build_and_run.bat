@echo off
rem Builds and runs the Archicad-free unit tests of the add-on geometry (MSVC from VS Build Tools 2022).
setlocal
set VCVARS="C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
call %VCVARS% >nul || exit /b 1
set OUT=%~dp0..\out\cpp
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /std:c++17 /W4 /WX /EHsc /Fo"%OUT%\\" /Fe"%OUT%\test_stair_railing_geometry.exe" "%~dp0test_stair_railing_geometry.cpp" || exit /b 1
"%OUT%\test_stair_railing_geometry.exe"
