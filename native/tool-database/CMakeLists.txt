cmake_minimum_required(VERSION 3.16)
project(linuxcnc_tool_database LANGUAGES CXX)

include(CTest)
find_package(SQLite3 REQUIRED)
option(LINUXCNC_TOOL_DATABASE_BUILD_TESTS "Build tool database storage tests" ${BUILD_TESTING})

# The same sources are built into LinuxCNC as lib/libtooldatabase.a; see
# linuxcnc-patches/sources. They use no LinuxCNC headers.
add_library(linuxcnc-tool-database STATIC src/tool_database.cc)
target_compile_features(linuxcnc-tool-database PUBLIC cxx_std_17)
target_include_directories(linuxcnc-tool-database PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(linuxcnc-tool-database PUBLIC SQLite::SQLite3)
target_compile_options(linuxcnc-tool-database PRIVATE -Wall -Wextra -Wpedantic)

if(LINUXCNC_TOOL_DATABASE_BUILD_TESTS)
  add_executable(tool-database-tests tests/tool_database_test.cc)
  target_link_libraries(tool-database-tests PRIVATE linuxcnc-tool-database)
  target_compile_options(tool-database-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME tool-database COMMAND tool-database-tests)
  set_tests_properties(tool-database PROPERTIES TIMEOUT 60)
endif()
