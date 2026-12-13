@echo off
REM Build PGO Profiler addon for Kerosene
REM Requires Visual Studio / MSVC Build Tools (run from Developer Command Prompt)

cl /nologo /std:c++17 /O2 /EHsc /MT /LD pgo_profiler.cpp /Fe:PGOProfiler.asi /link /NOLOGO shell32.lib
if %ERRORLEVEL% neq 0 (
    echo Build failed!
    exit /b 1
)
echo Built PGOProfiler.asi
