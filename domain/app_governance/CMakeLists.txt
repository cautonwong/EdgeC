# Pure app governance: registry state transitions, grant generation, quota.
add_library(edge_domain_app_governance STATIC src/domain_app_governance.c)
target_include_directories(edge_domain_app_governance PUBLIC include)
