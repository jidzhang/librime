@echo off
rem ============================================================
rem librime unit tests (x64), isolated from the shipped PGO build dirs.
rem   builds x64 Google Test into build-test-deps\gtest (lib\gtest.lib in
rem   the repo root is an x86 leftover and cannot link into x64 tests),
rem   configures build-test\ with BUILD_TEST=ON on the prebuilt x64 deps,
rem   builds target rime_test, runs it.
rem Usage:
rem   build-unit-test.bat                  build + run all tests
rem   build-unit-test.bat Syllabifier*     build + run a gtest_filter subset
rem   set MOQI_TEST_RECONFIGURE=1          force a fresh configure first
rem Filter: the argument (or the GTEST_FILTER environment variable) is passed
rem as --gtest_filter=...; a value already carrying the --gtest_filter= prefix
rem is forwarded as-is. Note: some shells (git bash cmd //c) truncate an
rem argument containing "=" -- use GTEST_FILTER or quote via cmd properly.
rem Configure runs when build-test\CMakeCache.txt is missing; delete
rem build-test (or set MOQI_TEST_RECONFIGURE=1) after changing flags here.
rem Never touches build\ or build-x86\ (PGO output). ASCII only.
rem ============================================================
setlocal
cd /d "%~dp0."
set RR=%~dp0
set BOOST_ROOT=%~dp0deps\boost-1.92.0
rem Note: `set FILTER=%~1` with no argument leaves FILTER defined-but-empty,
rem and substring expansion (%VAR:~0,N%) mis-parses in that state -- the
rem prefix check below uses the search-replace form instead, with goto guards.
set FILTER=%~1
if not defined FILTER if defined GTEST_FILTER set "FILTER=%GTEST_FILTER%"
if not defined FILTER goto have_filter
if not "%FILTER%"=="%FILTER:--gtest_filter=%" goto have_filter
set "FILTER=--gtest_filter=%FILTER%"
:have_filter
set GTEST_PREFIX=%RR%build-test-deps\gtest
set PFX=%GTEST_PREFIX%;%RR%.
call "%~dp0vcvars-detect.bat"
if errorlevel 1 (echo [unit-test] vcvars64 failed & exit /b 1)
if defined MOQI_TEST_RECONFIGURE if exist "%RR%build-test" (
  rmdir /s /q "%RR%build-test"
  if exist "%RR%build-test" (echo [unit-test] build-test not removable - close running tests and retry & exit /b 1)
)
if not exist "%GTEST_PREFIX%\lib\gtest.lib" (
  echo [unit-test] building x64 Google Test ...
  if exist "%RR%build-test-deps\gtest-build" rmdir /s /q "%RR%build-test-deps\gtest-build"
  cmake deps\googletest -B build-test-deps\gtest-build -G "Visual Studio 17 2022" -A x64 -T v143 ^
    -DCMAKE_POLICY_DEFAULT_CMP0091=NEW ^
    -DBUILD_SHARED_LIBS:BOOL=OFF -DBUILD_GMOCK:BOOL=OFF ^
    -DCMAKE_CONFIGURATION_TYPES:STRING="Release" ^
    -DCMAKE_BUILD_TYPE:STRING="Release" ^
    -DCMAKE_USER_MAKE_RULES_OVERRIDE:PATH="%RR%cmake\c_flag_overrides.cmake" ^
    -DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX:PATH="%RR%cmake\cxx_flag_overrides.cmake" ^
    -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
    -DCMAKE_INSTALL_PREFIX:PATH="%GTEST_PREFIX%" > "%RR%build-test-gtest.log" 2>&1
  if errorlevel 1 (echo [unit-test] gtest configure failed, see build-test-gtest.log & exit /b 1)
  cmake --build build-test-deps\gtest-build --config Release --target install >> "%RR%build-test-gtest.log" 2>&1
  if errorlevel 1 (echo [unit-test] gtest build failed, see build-test-gtest.log & exit /b 1)
)
if not exist "%RR%build-test\CMakeCache.txt" (
  echo [unit-test] configuring build-test ...
  cmake . -B build-test -G "Visual Studio 17 2022" -A x64 -T v143 ^
    -DCMAKE_CONFIGURATION_TYPES:STRING="Release" ^
    -DCMAKE_BUILD_TYPE:STRING="Release" ^
    -DCMAKE_USER_MAKE_RULES_OVERRIDE:PATH="%RR%cmake\c_flag_overrides.cmake" ^
    -DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX:PATH="%RR%cmake\cxx_flag_overrides.cmake" ^
    -DCMAKE_EXE_LINKER_FLAGS_INIT:STRING="-llibcmt" ^
    -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
    -DBUILD_STATIC=ON -DBUILD_SHARED_LIBS=ON -DBUILD_TEST=ON -DENABLE_LOGGING=ON ^
    -DCMAKE_PREFIX_PATH:PATH="%PFX%" > "%RR%build-test-configure.log" 2>&1
  if errorlevel 1 (echo [unit-test] configure failed, see build-test-configure.log & exit /b 1)
)
echo [unit-test] building rime_test ...
cmake --build build-test --config Release --target rime_test > "%RR%build-test-build.log" 2>&1
if errorlevel 1 (echo [unit-test] build failed, see build-test-build.log & exit /b 1)
set EXEDIR=%RR%build-test\test\Release
set EXE=%EXEDIR%\rime_test.exe
if not exist "%EXE%" (echo [unit-test] rime_test.exe not found under build-test\test\Release & exit /b 1)
rem the test executable takes rime.dll from its own directory; its working
rem directory must be build-test\test, where rime_test_data copies the yaml files
copy /y "%RR%build-test\bin\Release\rime.dll" "%EXEDIR%" >nul || (echo [unit-test] rime.dll copy failed - close old test runs & exit /b 1)
echo [unit-test] running: %EXE% %FILTER%
pushd "%RR%build-test\test"
"%EXE%" %FILTER%
set RC=%ERRORLEVEL%
popd
echo [unit-test] exit code %RC%
exit /b %RC%
