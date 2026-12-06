add_library(demo_c STATIC src/demo.c)
target_include_directories(demo_c PUBLIC include)
target_link_libraries(demo_c PUBLIC infra_core)
