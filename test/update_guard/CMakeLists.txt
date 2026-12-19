add_executable(UpdateGuardTest UpdateGuardTest.cpp)

target_include_directories(UpdateGuardTest PRIVATE ../../src)

target_link_libraries(UpdateGuardTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(UpdateGuardTest)
