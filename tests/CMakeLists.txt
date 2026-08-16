find_package(Boost 1.80 REQUIRED COMPONENTS unit_test_framework)

file(GLOB PMDATA_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

set(PMDATA_EXPORT_TEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/exports")

add_executable(pmdata_tests ${PMDATA_TEST_SOURCES})
target_link_libraries(pmdata_tests PRIVATE pmdata_core Boost::unit_test_framework)
target_compile_definitions(pmdata_tests PRIVATE
  BOOST_TEST_DYN_LINK
  PMDATA_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
  PMDATA_EXPORT_TEST_DIR="${PMDATA_EXPORT_TEST_DIR}")

add_test(NAME pmdata_unit COMMAND pmdata_tests --log_level=test_suite)
set_tests_properties(pmdata_unit PROPERTIES FIXTURES_SETUP pmdata_exports)

# The Parquet and XLSX writers are hand-rolled, so their output is checked with
# readers this project does not control. Skipped when they are unavailable --
# CI must not depend on optional Python packages any more than on live APIs.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  execute_process(
    COMMAND ${Python3_EXECUTABLE} -c "import pyarrow, openpyxl"
    RESULT_VARIABLE PMDATA_PYTHON_READERS
    OUTPUT_QUIET ERROR_QUIET)
  if(PMDATA_PYTHON_READERS EQUAL 0)
    add_test(NAME pmdata_export_formats
      COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/check_exports.py"
              "${PMDATA_EXPORT_TEST_DIR}")
    set_tests_properties(pmdata_export_formats PROPERTIES FIXTURES_REQUIRED pmdata_exports)
    message(STATUS "pmdata: Parquet/XLSX round-trip test enabled (pyarrow + openpyxl found)")
  else()
    message(STATUS "pmdata: skipping Parquet/XLSX round-trip test (needs pyarrow + openpyxl)")
  endif()
endif()
