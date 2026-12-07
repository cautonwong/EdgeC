# Pure app governance: registry state transitions, grant generation, quota,
# and the in-memory grant snapshot used by the zero-SQLite hot path.
add_library(edge_domain_app_governance STATIC
    src/domain_app_governance.c
    src/app_grant_cache.c
)
target_include_directories(edge_domain_app_governance PUBLIC include)
