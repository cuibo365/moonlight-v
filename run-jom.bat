@echo off
call "D:\workspace-buddy\environment\tools\VSBuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set "PATH=D:\workspace-buddy\environment\qt\6.8.3\msvc2022_64\bin;%~dp0scripts;%PATH%"
cd /d "%~dp0build\qmake-probe"
jom -j 8
cd /d "%~dp0"
echo ===BUILD_EXIT=%ERRORLEVEL%===
