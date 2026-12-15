cmake_minimum_required(VERSION 3.20)
project(CLIENIX VERSION 1.0.3 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Dormant Paid Licensing Toggle: Keep OFF (0) for 100% free distribution right now;
# switch to ON (1) in a future release to activate paid license key verification.
option(CLIENIX_ENABLE_LICENSING "Enable paid license key verification" OFF)

set(CLIENIX_APP_VERSION "1.0.3" CACHE STRING "CLIENIX Semantic Version")
set(CLIENIX_REPO_HEX "" CACHE STRING "XOR-encoded GitHub repository slug for silent updates")
set(SQLITE_AMALGAMATION_DIR "${CMAKE_SOURCE_DIR}/vendor/sqlite" CACHE PATH "Path containing sqlite3.c and sqlite3.h")
set(WEBVIEW2_DIR "${CMAKE_SOURCE_DIR}/vendor/webview2" CACHE PATH "Path to WebView2 native SDK (include + x64/WebView2LoaderStatic.lib)")
set(PG_ROOT "" CACHE PATH "Path to PostgreSQL installation containing include/ and lib/libpq.lib")

if(MSVC)
  add_compile_options(/utf-8 /W3)
endif()

# 1) Build & run pure C++ icon generator -> clienix.ico
add_executable(clienix_gen_icon src/make_icon.cpp)
set(GENERATED_ICO "${CMAKE_BINARY_DIR}/clienix.ico")
add_custom_command(
  OUTPUT "${GENERATED_ICO}"
  COMMAND clienix_gen_icon "${GENERATED_ICO}"
  DEPENDS clienix_gen_icon
  COMMENT "Generating multi-resolution clienix.ico in pure C++"
)
add_custom_target(clienix_icon DEPENDS "${GENERATED_ICO}")
set_source_files_properties("${GENERATED_ICO}" PROPERTIES GENERATED TRUE)
set_source_files_properties(src/app.rc PROPERTIES OBJECT_DEPENDS "${GENERATED_ICO}")

# 2) Build CLIENIX desktop executable (Win32 + WebView2 + SQLite3 + PostgreSQL libpq)
set(CLIENIX_SOURCES
  src/main.cpp
  src/db_engine.cpp
  "${SQLITE_AMALGAMATION_DIR}/sqlite3.c"
  src/app.rc
)

add_executable(CLIENIX WIN32 ${CLIENIX_SOURCES})
add_dependencies(CLIENIX clienix_icon)

target_include_directories(CLIENIX PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_BINARY_DIR}"
  "${SQLITE_AMALGAMATION_DIR}"
  "${WEBVIEW2_DIR}/build/native/include"
  "${PG_ROOT}/include"
)

target_compile_definitions(CLIENIX PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  _CRT_SECURE_NO_WARNINGS
  CLIENIX_HAS_SQLITE=1
  CLIENIX_HAS_LIBPQ=1
  CLIENIX_APP_VERSION="${CLIENIX_APP_VERSION}"
  $<$<BOOL:${CLIENIX_ENABLE_LICENSING}>:CLIENIX_LICENSING_ENABLED=1>
  $<$<NOT:$<BOOL:${CLIENIX_ENABLE_LICENSING}>>:CLIENIX_LICENSING_ENABLED=0>
)

if(NOT "${CLIENIX_REPO_HEX}" STREQUAL "")
  target_compile_definitions(CLIENIX PRIVATE CLIENIX_REPO_HEX="${CLIENIX_REPO_HEX}")
endif()

target_link_libraries(CLIENIX PRIVATE
  "${WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
  "${PG_ROOT}/lib/libpq.lib"
  $<$<CXX_COMPILER_ID:MSVC>:delayimp>
  winhttp
  crypt32
  dwmapi
  shlwapi
  shell32
  ole32
  comdlg32
  advapi32
  user32
  gdi32
  gdiplus
  winspool
)

if(MSVC)
  target_link_options(CLIENIX PRIVATE "/DELAYLOAD:libpq.dll")
endif()

# 3) Stage final installation payload cleanly into ${CMAKE_BINARY_DIR}/stage_app
set(STAGE_DIR "${CMAKE_BINARY_DIR}/stage_app")
add_custom_command(TARGET CLIENIX POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${STAGE_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:CLIENIX> "${STAGE_DIR}/CLIENIX.exe"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GENERATED_ICO}" "${STAGE_DIR}/clienix.ico"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/ui" "${STAGE_DIR}/ui"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${STAGE_DIR}/sql"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/sql/setup_postgres.sql" "${STAGE_DIR}/sql/setup_postgres.sql"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/docs/POSTGRES_SETUP_AR.txt" "${STAGE_DIR}/POSTGRES_SETUP_AR.txt"
)
