# CAN classic frames, J1939 identifiers/signals/transport, CANopen basics,
# caller-granted fd transport, and zero-heap device profile parsing.
# Pure C11, no heap, no writable globals.
add_library(edge_can_j1939_codec STATIC
    src/can_j1939_codec.c
    src/can_j1939_tp.c
    src/canopen_codec.c
    src/can_j1939_transport.c
    src/can_j1939_profile.c
)
target_include_directories(edge_can_j1939_codec PUBLIC include)
target_link_libraries(edge_can_j1939_codec PUBLIC edge_common_interface PRIVATE m)
