@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
cl /nologo /utf-8 /O2 /EHa /MT /std:c++17 /LD fst.cpp /Fe:winhttp.dll /link /NOLOGO /MAP:winhttp.map
