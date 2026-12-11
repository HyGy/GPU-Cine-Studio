# Unit tests (configure with -DGCS_BUILD_TESTS=ON; run with ctest).
find_package(Qt6 REQUIRED COMPONENTS Test)

foreach(t tst_mcpcommon tst_mcpsession)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} PRIVATE gcs_mcp_common Qt6::Test)
    add_test(NAME ${t} COMMAND ${t})
endforeach()
