# Unit tests (configure with -DGCS_BUILD_TESTS=ON; run with ctest).
find_package(Qt6 REQUIRED COMPONENTS Test)

foreach(t tst_mcpcommon tst_mcpsession tst_schemacheck tst_timefmt)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} PRIVATE gcs_mcp_common Qt6::Test)
    # tst_schemacheck reads src/core/ai/schemas/*.json from the source tree.
    target_compile_definitions(${t} PRIVATE GCS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    add_test(NAME ${t} COMMAND ${t})
endforeach()
