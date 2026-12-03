# This file is included by DuckDB's build system. It specifies which extension to load

# Extension from this repo
duckdb_extension_load(unity_catalog
    SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}
    LOAD_TESTS
)

# NOTE: replace with SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../delta for local dev
duckdb_extension_load(delta
    GIT_URL https://github.com/duckdb/duckdb-delta
    GIT_TAG 183f961e7f3c86102a8ec2b2b9fc0043ac7a0999 # main 2026-11-19 pin (duckdb-delta#436 interval reads; also #430, #431)
    SUBMODULES extension-ci-tools
)
