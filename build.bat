@echo off
setlocal

set "ROOT=%~dp0"
set "BUILD_DIR=%ROOT%build"
if not exist "%BUILD_DIR%" mkdir "%BUILD_DIR%"

call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo
if errorlevel 1 exit /b 1

python "%ROOT%assets\make_ico.py"
if errorlevel 1 exit /b 1

rc.exe /nologo /I "%ROOT%src" /fo "%BUILD_DIR%\app.res" "%ROOT%src\app.rc"
if errorlevel 1 exit /b 1

cl.exe /nologo /std:c++20 /O2 /MT /EHsc /W4 /WX /DUNICODE /D_UNICODE /DNOMINMAX ^
    /Fo"%BUILD_DIR%\\" /Fe"%ROOT%RC2PDF.exe" ^
    "%ROOT%src\main.cpp" ^
    "%ROOT%src\pdf_writer.cpp" ^
    "%ROOT%src\shell_reg.cpp" ^
    "%ROOT%src\com_drop_target.cpp" ^
    "%ROOT%src\toast_window.cpp" ^
    "%ROOT%src\ui_window.cpp" ^
    "%BUILD_DIR%\app.res" ^
    /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib advapi32.lib shell32.lib shlwapi.lib ole32.lib windowscodecs.lib d2d1.lib dwrite.lib dwmapi.lib comctl32.lib
if errorlevel 1 exit /b 1

echo Built %ROOT%RC2PDF.exe successfully.
