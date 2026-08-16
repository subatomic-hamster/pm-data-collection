find_package(Boost 1.80 REQUIRED COMPONENTS unit_test_framework)

file(GLOB PMDATA_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

add_executable(pmdata_tests ${PMDATA_TEST_SOURCES})
target_link_libraries(pmdata_tests PRIVATE pmdata_core Boost::unit_test_framework)
target_compile_definitions(pmdata_tests PRIVATE
  BOOST_TEST_DYN_LINK
  PMDATA_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

add_test(NAME pmdata_unit COMMAND pmdata_tests --log_level=test_suite)
