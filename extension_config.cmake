# This file is included by DuckDB's build system. It specifies which extension to load

# Extension from this repo
duckdb_extension_load(unity_catalog
    SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}
    LOAD_TESTS
)

# NOTE: replace with SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../delta for local dev
duckdb_extension_load(delta
    GIT_URL https://github.com/benomatic42/duckdb-delta
    GIT_TAG 1f017a7733892f780935a435a03f5a53f9fc3a54 # TEMP: duckdb/duckdb-delta#446 head; move to duckdb/duckdb-delta and its merge commit
    SUBMODULES extension-ci-tools
)
