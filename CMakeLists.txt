cmake_minimum_required(VERSION 3.20)
project(CLIENIX LANGUAGES C CXX)

option(CLIENIX_ENABLE_LICENSING "Enable paid licensing checks" OFF)
set(CLIENIX_APP_VERSION "1.0.3" CACHE STRING "CLIENIX application version")
set(CLIENIX_REPO_HEX "" CACHE STRING "XOR-encoded GitHub repository slug")
set(PG_ROOT "" CACHE PATH "PostgreSQL installation directory")

add_executable(make_icon tools/make_icon.cpp)
set_target_properties(make_icon PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

set(CLIENIX_ICON_PATH "${CMAKE_CURRENT_BINARY_DIR}/clienix.ico")
add_custom_command(
  OUTPUT "${CLIENIX_ICON_PATH}"
  COMMAND make_icon "${CLIENIX_ICON_PATH}"
  DEPENDS make_icon
  COMMENT "Generating clienix.ico"
  VERBATIM
)

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/app.rc" "${CMAKE_CURRENT_BINARY_DIR}/app.rc" COPYONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/app.rc" PROPERTIES
  OBJECT_DEPENDS "${CLIENIX_ICON_PATH}"
)

add_library(clienix_sqlite STATIC vendor/sqlite/sqlite3.c)
target_include_directories(clienix_sqlite PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/sqlite")
target_compile_definitions(clienix_sqlite PRIVATE
  SQLITE_ENABLE_FTS5=1
  SQLITE_ENABLE_JSON1=1
)

add_executable(CLIENIX WIN32
  src/main.cpp
  src/db_engine.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/app.rc"
)
target_compile_features(CLIENIX PRIVATE cxx_std_20)
if(MSVC)
  target_compile_options(CLIENIX PRIVATE /utf-8 /EHsc)
endif()

target_include_directories(CLIENIX PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/vendor/sqlite"
  "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/build/native/include"
  "${CMAKE_CURRENT_BINARY_DIR}"
)

set(WV2_STATIC_LIB "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/build/native/x64/WebView2LoaderStatic.lib")
if(NOT EXISTS "${WV2_STATIC_LIB}")
  message(FATAL_ERROR "WebView2LoaderStatic.lib not found at ${WV2_STATIC_LIB}")
endif()

target_link_libraries(CLIENIX PRIVATE
  clienix_sqlite
  "${WV2_STATIC_LIB}"
  dwmapi
  ole32
  shell32
  comdlg32
  winspool
  crypt32
  winhttp
  gdiplus
  shlwapi
  advapi32
  ws2_32
  secur32
)

if(PG_ROOT AND EXISTS "${PG_ROOT}/include/libpq-fe.h" AND EXISTS "${PG_ROOT}/lib/libpq.lib")
  target_include_directories(CLIENIX PRIVATE "${PG_ROOT}/include")
  target_link_libraries(CLIENIX PRIVATE "${PG_ROOT}/lib/libpq.lib")
  target_compile_definitions(CLIENIX PRIVATE CLIENIX_HAS_LIBPQ=1)
else()
  target_compile_definitions(CLIENIX PRIVATE CLIENIX_HAS_LIBPQ=0)
endif()

set(_CLIENIX_LIC_VAL 0)
if(CLIENIX_ENABLE_LICENSING)
  set(_CLIENIX_LIC_VAL 1)
endif()

target_compile_definitions(CLIENIX PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
  _CRT_SECURE_NO_WARNINGS
  CLIENIX_HAS_SQLITE=1
  CLIENIX_LICENSING_ENABLED=${_CLIENIX_LIC_VAL}
  CLIENIX_APP_VERSION="${CLIENIX_APP_VERSION}"
  CLIENIX_REPO_HEX="${CLIENIX_REPO_HEX}"
)

set(STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/stage_app")
add_custom_target(stage_clienix ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory "${STAGE_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:CLIENIX>" "${STAGE_DIR}/CLIENIX.exe"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CLIENIX_ICON_PATH}" "${STAGE_DIR}/clienix.ico"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/ui" "${STAGE_DIR}/ui"
  DEPENDS CLIENIX "${CLIENIX_ICON_PATH}"
  COMMENT "Staging CLIENIX app into ${STAGE_DIR}"
  VERBATIM
)
