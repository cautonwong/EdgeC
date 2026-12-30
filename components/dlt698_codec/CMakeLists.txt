# dlt698-codec CBB: DL/T 698.45 frame/HCS/FCS/A-XDR pure codec.
# Extracted verbatim from foundation edge_codec (Stage 9); the only
# consumer port is the caller-allocated net_buf buffer.
add_library(edge_dlt698_codec STATIC
    src/dlt698_codec.c
)
target_include_directories(edge_dlt698_codec PUBLIC include)
target_link_libraries(edge_dlt698_codec PUBLIC edge_common_interface edge_netbuf)
