@echo off
rem Called after dependency installation, in the MMEX build directory.
rem This script intentionally changes the calling environment (no SETLOCAL).
if not "%MMEX_LOAN_TRY_CLCACHE%"=="1" exit /b 0
if /i "%APPVEYOR_REPO_TAG%"=="true" exit /b 0
if not defined CLCACHE_CL goto fallback
if not exist "%CLCACHE_CL%" goto fallback

rem clcache 4.1.0 predates VS2022. Use preprocessor-based keys rather
rem than direct-mode manifests, which can miss INCLUDE environment changes.
rem Preserve a bounded, isolated object cache across test jobs.
set "CLCACHE_NODIRECT=1"
set "CLCACHE_DISABLE="
clcache -M 536870912 || goto fallback
clcache -z || goto fallback
python "%APPVEYOR_BUILD_FOLDER%\util\appveyor-loan-cache-probe.py" || goto fallback
rem Report only the real MMEX build statistics after this probe.
clcache -z || goto fallback
echo [%DATE% %TIME%] Experimental compiler cache enabled for MMEX
exit /b 0

:fallback
set "CLCACHE_DISABLE=1"
echo [%DATE% %TIME%] Compiler cache probe failed or unavailable: using ordinary MSVC compilation
exit /b 0
