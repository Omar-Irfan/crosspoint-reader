add_executable(BookSyncPlanTest
  BookSyncPlanTest.cpp
  ${REPO_ROOT}/src/util/BookSyncPlan.cpp
  ${REPO_ROOT}/src/util/Sha256.cpp
)

target_include_directories(BookSyncPlanTest PRIVATE
  ${REPO_ROOT}/src/util
  ${REPO_ROOT}/lib/Utf8
)

target_link_libraries(BookSyncPlanTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(BookSyncPlanTest)
