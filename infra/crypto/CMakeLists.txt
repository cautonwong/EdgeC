# infra/crypto/CMakeLists.txt
#
# Security mechanisms (license, ESAM, SOS/DPI). Kept as a separate infra module
# so edge_infra remains storage/bus/NPU and products can opt into security.
set(SEC_SOURCES
    src/license_engine.c
    src/edge_esam_driver.c
    src/edge_sos_dscp.c
    src/edge_crypto_openssl.c
    src/edge_gm_soft_hsm.c
)

# Compile the DPI entry points unconditionally so optional guard-port wiring
# always links. Enforcement still depends on a composition root calling
# dpi_engine_create_in().
list(APPEND SEC_SOURCES src/edge_guard_dpi.c)

add_library(edge_infra_security STATIC
    ${SEC_SOURCES}
)

target_include_directories(edge_infra_security PUBLIC include)
find_package(OpenSSL REQUIRED)
target_link_libraries(edge_infra_security PUBLIC
    edge_core
    edge_log
    edge_foundation
    edge_common_interface
)
target_link_libraries(edge_infra_security PRIVATE OpenSSL::Crypto)
