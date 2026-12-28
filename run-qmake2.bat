@echo off
rem Build MSVC env manually (bypass vcvars64.bat, which needs reg.exe/vswhere)
set "MSVC=D:\workspace-buddy\environment\tools\VSBuildTools\VC\Tools\MSVC\14.44.35207"
set "SDKROOT=C:\Program Files (x86)\Windows Kits\10"
set "SDKVER=10.0.26100.0"
set "PATH=%MSVC%\bin\Hostx64\x64;%SDKROOT%\bin\%SDKVER%\x64;D:\workspace-buddy\environment\qt\6.8.3\msvc2022_64\bin;%PATH%"
set "INCLUDE=%MSVC%\include;%SDKROOT%\Include\%SDKVER%\ucrt;%SDKROOT%\Include\%SDKVER%\um;%SDKROOT%\Include\%SDKVER%\shared;%SDKROOT%\Include\%SDKVER%\winrt;%SDKROOT%\Include\%SDKVER%\cppwinrt"
set "LIB=%MSVC%\lib\x64;%SDKROOT%\Lib\%SDKVER%\ucrt\x64;%SDKROOT%\Lib\%SDKVER%\um\x64"
cd /d "%~dp0build\qmake-probe"
qmake ..\..\moonlight-qt.pro CONFIG+=disable-pyrowave -r
cd /d "%~dp0"
echo ===QMAKE_EXIT=%ERRORLEVEL%===
