add_executable(serial_policy_test
  SerialPolicyTest.cpp
  ${REPO_ROOT}/src/serial/SerialPolicy.cpp
)
target_compile_definitions(serial_policy_test PRIVATE CROSSPOINT_SERIAL_READER)
target_include_directories(serial_policy_test PRIVATE ${REPO_ROOT}/src/serial)
target_link_libraries(serial_policy_test PRIVATE GTest::gtest_main crosspoint_test_common)
gtest_discover_tests(serial_policy_test)

find_path(SERIAL_MBEDTLS_INCLUDE mbedtls/sha256.h)
find_library(SERIAL_MBEDCRYPTO mbedcrypto)
if(SERIAL_MBEDTLS_INCLUDE AND SERIAL_MBEDCRYPTO)
  find_package(EXPAT REQUIRED)
  find_path(SERIAL_JSON_INCLUDE ArduinoJson.h HINTS ${REPO_ROOT}/.pio/libdeps/x4c-serial/ArduinoJson/src)
  if(NOT SERIAL_JSON_INCLUDE)
    FetchContent_Declare(serial_test_json GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2)
    FetchContent_MakeAvailable(serial_test_json)
    set(SERIAL_JSON_INCLUDE ${serial_test_json_SOURCE_DIR}/src)
  endif()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(SERIAL_FIXTURE ${CMAKE_CURRENT_BINARY_DIR}/chapter.epub)
  add_custom_command(OUTPUT ${SERIAL_FIXTURE}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/make_fixture.py ${SERIAL_FIXTURE}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/make_fixture.py ${REPO_ROOT}/server/serial_server/packager.py)
  add_executable(serial_store_test SerialStoreTest.cpp ${SERIAL_FIXTURE}
    ${REPO_ROOT}/src/serial/SerialStore.cpp ${REPO_ROOT}/src/serial/SerialPolicy.cpp)
  target_compile_definitions(serial_store_test PRIVATE CROSSPOINT_SERIAL_READER SERIAL_FIXTURE="${SERIAL_FIXTURE}")
  target_include_directories(serial_store_test PRIVATE stubs ${REPO_ROOT}/src/serial ${SERIAL_JSON_INCLUDE} ${SERIAL_MBEDTLS_INCLUDE})
  target_link_libraries(serial_store_test PRIVATE GTest::gtest_main crosspoint_test_common ${SERIAL_MBEDCRYPTO} EXPAT::EXPAT)
  gtest_discover_tests(serial_store_test)
else()
  message(WARNING "SerialStore fault tests require mbedTLS development headers/library")
endif()

add_executable(serial_file_budget_test FileWriteBudgetTest.cpp)
target_include_directories(serial_file_budget_test PRIVATE ${REPO_ROOT}/lib/hal)
target_link_libraries(serial_file_budget_test PRIVATE GTest::gtest_main crosspoint_test_common)
gtest_discover_tests(serial_file_budget_test)
