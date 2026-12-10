@echo off
rem Test-only build: FST with nothing patched but the F9 trigger (for unmodded comparison scans).
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
cl /nologo /utf-8 /O2 /EHa /MT /std:c++17 /LD /DFST_ONLY_F9 fst.cpp /Fe:winhttp_onlyf9.dll /Fo:fst_onlyf9.obj /link /NOLOGO
