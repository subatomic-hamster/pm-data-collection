file(GLOB_RECURSE PMDATA_LIB_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(REMOVE_ITEM PMDATA_LIB_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp")

add_library(pmdata_core STATIC ${PMDATA_LIB_SOURCES})

target_include_directories(pmdata_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_BINARY_DIR}/generated)

target_link_libraries(pmdata_core PUBLIC
  Boost::json
  Boost::program_options
  OpenSSL::SSL
  OpenSSL::Crypto
  ZLIB::ZLIB
  CURL::libcurl
  Threads::Threads
  pmdata_sqlite)

target_compile_options(pmdata_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
if(PMDATA_WERROR)
  target_compile_options(pmdata_core PRIVATE -Werror)
endif()

# Beast/Asio pull in a lot of template machinery; separate compilation of the
# Asio service tables keeps rebuild times sane.
target_compile_definitions(pmdata_core PUBLIC
  BOOST_ASIO_NO_DEPRECATED
  BOOST_ASIO_HAS_CO_AWAIT
  BOOST_BEAST_USE_STD_STRING_VIEW)

add_executable(pmdata main.cpp)
target_link_libraries(pmdata PRIVATE pmdata_core)

install(TARGETS pmdata RUNTIME DESTINATION bin)
