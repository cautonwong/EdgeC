find_package(QuickJS REQUIRED)
# components/data_plane/stream_ring/CMakeLists.txt

file(GLOB STAGE_SOURCES src/stage_*.c)

set(STREAM_SOURCES
    src/stream_engine.c
    src/pipeline_loader.c
    src/stream_dump.c
    src/standard_stages.c
    src/dsp_stages.c
    src/aggregator.c
    src/energy_integrator.c
    src/script_loader.c
    src/stream_sql_dag.c
    src/mpc_dispatcher.c
    src/edge_tensor_pipeline.c
    src/control_algo.c
    src/radar_algo.c
    ${STAGE_SOURCES}
)

# QuickJS 脚本引擎: pipeline_loader/script_loader 无条件引用其符号，必须恒编译
list(APPEND STREAM_SOURCES
    src/js_stage.c
    src/js_engine.c
)

add_library(edge_stream STATIC
    ${STREAM_SOURCES}
)

target_include_directories(edge_stream PUBLIC include)
target_link_libraries(edge_stream PUBLIC edge_log edge_math edge_core edge_common_interface edge_foundation)
target_link_libraries(edge_stream PRIVATE edge_runtime QuickJS::QuickJS)
