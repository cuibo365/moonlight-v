@echo off
call "D:\workspace-buddy\environment\tools\VSBuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set "PATH=D:\workspace-buddy\environment\qt\6.8.3\msvc2022_64\bin;%PATH%"
cd /d "%~dp0build\qmake-probe"
qmake ..\..\moonlight-qt.pro CONFIG+=disable-pyrowave -r
cd /d "%~dp0"
echo ===QMAKE_EXIT=%ERRORLEVEL%===
