cmake_minimum_required(VERSION 3.24)
project(pmdata
  VERSION 0.1.0
  DESCRIPTION "Polymarket institutional-grade market data collector"
  LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(PMDATA_BUILD_TESTS "Build unit tests" ON)
option(PMDATA_WERROR "Treat warnings as errors" OFF)

if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)  # use Boost's own CMake config package
endif()

find_package(Threads REQUIRED)
find_package(OpenSSL 3.0 REQUIRED)
find_package(ZLIB REQUIRED)
find_package(CURL REQUIRED)
find_package(Boost 1.80 REQUIRED COMPONENTS json program_options)

include(FetchContent)

# SQLite is only shipped as a runtime library on many distros (no dev headers),
# so the amalgamation is fetched and compiled in. Pinned by hash.
find_path(SQLite3_INCLUDE_DIR sqlite3.h)
find_library(SQLite3_LIBRARY sqlite3)
if(SQLite3_INCLUDE_DIR AND SQLite3_LIBRARY)
  add_library(pmdata_sqlite INTERFACE)
  target_include_directories(pmdata_sqlite INTERFACE ${SQLite3_INCLUDE_DIR})
  target_link_libraries(pmdata_sqlite INTERFACE ${SQLite3_LIBRARY})
  message(STATUS "pmdata: using system SQLite ${SQLite3_LIBRARY}")
else()
  message(STATUS "pmdata: system SQLite headers not found, fetching amalgamation")
  FetchContent_Declare(sqlite_amalgamation
    URL      https://www.sqlite.org/2026/sqlite-amalgamation-3510200.zip
    URL_HASH SHA256=6e2a845a493026bdbad0618b2b5a0cf48584faab47384480ed9f592d912f23ec
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(sqlite_amalgamation)
  add_library(pmdata_sqlite STATIC ${sqlite_amalgamation_SOURCE_DIR}/sqlite3.c)
  target_include_directories(pmdata_sqlite SYSTEM PUBLIC ${sqlite_amalgamation_SOURCE_DIR})
  target_compile_definitions(pmdata_sqlite PUBLIC
    SQLITE_THREADSAFE=1 SQLITE_DQS=0 SQLITE_OMIT_DEPRECATED SQLITE_ENABLE_COLUMN_METADATA)
  target_link_libraries(pmdata_sqlite PRIVATE ${CMAKE_DL_LIBS})
  target_compile_options(pmdata_sqlite PRIVATE -w)  # vendored source, not ours to fix
endif()

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.h.in
  ${CMAKE_CURRENT_BINARY_DIR}/generated/pmdata/version.h @ONLY)

add_subdirectory(src)

if(PMDATA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
