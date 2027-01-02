# EdgePackaging.cmake - F5 release packaging assets.
#
# Installs the runtime configuration, systemd unit files, sysusers/tmpfiles
# metadata, licenses and SBOM into the CPack staging tree, and bundles the
# private shared libraries from .local/<platform>/lib that the installed ELFs
# actually need (DT_NEEDED) into <prefix>/lib, preserving the SONAME symlink
# chain.

# ---------------------------------------------------------------------------
# systemd units
# ---------------------------------------------------------------------------
# edge-webd@.service is intentionally NOT installed: no CMake target builds or
# installs an /usr/bin/edge-webd binary (go/cmd/edge-webd is not part of the
# CPack artifact), so shipping that unit would point ExecStart at a missing
# path. It stays in deploy/systemd for the Go/web deployment only.
install(FILES
        "${CMAKE_SOURCE_DIR}/targets/iems/systemd/edge-iems.service"
        "${CMAKE_SOURCE_DIR}/targets/dcu/systemd/edge-dcu.service"
        "${CMAKE_SOURCE_DIR}/deploy/systemd/edgeos-launcher.service"
        "${CMAKE_SOURCE_DIR}/deploy/systemd/edgeos-launcher-helper.service"
        DESTINATION lib/systemd/system)

# ---------------------------------------------------------------------------
# sysusers.d / tmpfiles.d
# ---------------------------------------------------------------------------
install(FILES
        "${CMAKE_SOURCE_DIR}/packaging/sysusers/edgec.conf"
        DESTINATION lib/sysusers.d)
install(FILES
        "${CMAKE_SOURCE_DIR}/packaging/tmpfiles/edgec.conf"
        DESTINATION lib/tmpfiles.d)

# ---------------------------------------------------------------------------
# Default configuration under /etc
# ---------------------------------------------------------------------------
# With CPACK_PACKAGING_INSTALL_PREFIX=/usr, "../etc/<dir>" resolves to
# "<staging>/etc/<dir>" in both the TGZ and DEB generators (verified by
# check_package_contents.py), instead of the /usr/etc/<dir> that a plain
# "etc/<dir>" destination would produce.
install(FILES
        "${CMAKE_SOURCE_DIR}/packaging/etc/edgec/iems.json"
        "${CMAKE_SOURCE_DIR}/packaging/etc/edgec/dcu.json"
        "${CMAKE_SOURCE_DIR}/packaging/etc/edgec/README.md"
        "${CMAKE_SOURCE_DIR}/config/zlog.conf"
        DESTINATION ../etc/edgec)
install(FILES
        "${CMAKE_SOURCE_DIR}/packaging/etc/edgeos/launcher-peers.conf"
        "${CMAKE_SOURCE_DIR}/packaging/etc/edgeos/README.md"
        DESTINATION ../etc/edgeos)

# ---------------------------------------------------------------------------
# Licenses, notice and SBOM
# ---------------------------------------------------------------------------
install(FILES
        "${CMAKE_SOURCE_DIR}/LICENSE"
        "${CMAKE_SOURCE_DIR}/NOTICE"
        "${CMAKE_SOURCE_DIR}/README.md"
        DESTINATION share/doc/edgec)
install(FILES
        "${CMAKE_SOURCE_DIR}/third-party/open62541/LICENSE"
        "${CMAKE_SOURCE_DIR}/third-party/open62541/LICENSE-CC0"
        DESTINATION share/doc/edgec/third-party/open62541)

set(EDGEC_SBOM_DIR "${CMAKE_BINARY_DIR}/sbom")
# Prefer an explicit SOURCE_DATE_EPOCH; otherwise pin to the HEAD commit time
# so two builds of the same commit produce byte-identical SBOM timestamps.
set(EDGEC_SBOM_EPOCH "")
if(DEFINED ENV{SOURCE_DATE_EPOCH} AND NOT "$ENV{SOURCE_DATE_EPOCH}" STREQUAL "")
    set(EDGEC_SBOM_EPOCH "$ENV{SOURCE_DATE_EPOCH}")
else()
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" log -1 --format=%ct
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            OUTPUT_VARIABLE _edgec_git_epoch
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        if(NOT "${_edgec_git_epoch}" STREQUAL "")
            set(EDGEC_SBOM_EPOCH "${_edgec_git_epoch}")
        endif()
    endif()
endif()
if("${EDGEC_SBOM_EPOCH}" STREQUAL "")
    set(EDGEC_SBOM_EPOCH "0")
endif()

add_custom_command(
    OUTPUT "${EDGEC_SBOM_DIR}/sbom.spdx.json"
           "${EDGEC_SBOM_DIR}/sbom.cyclonedx.json"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${EDGEC_SBOM_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E env "SOURCE_DATE_EPOCH=${EDGEC_SBOM_EPOCH}"
            "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/ci/generate_sbom.py"
            --root "${CMAKE_SOURCE_DIR}" --out "${EDGEC_SBOM_DIR}"
    DEPENDS "${CMAKE_SOURCE_DIR}/ci/generate_sbom.py"
            "${CMAKE_SOURCE_DIR}/ci/dependencies.json"
            "${CMAKE_SOURCE_DIR}/ci/local-components.json"
            "${CMAKE_SOURCE_DIR}/ci/third-party.json"
    COMMENT "Generating SPDX + CycloneDX SBOMs"
    VERBATIM)
add_custom_target(edgec_sbom ALL
    DEPENDS "${EDGEC_SBOM_DIR}/sbom.spdx.json"
            "${EDGEC_SBOM_DIR}/sbom.cyclonedx.json")
install(FILES
        "${EDGEC_SBOM_DIR}/sbom.spdx.json"
        "${EDGEC_SBOM_DIR}/sbom.cyclonedx.json"
        DESTINATION share/doc/edgec)

# ---------------------------------------------------------------------------
# Private runtime shared libraries
# ---------------------------------------------------------------------------
# Runs at install time (including CPack staging) so it inspects the actual
# installed ELF DT_NEEDED entries rather than a static list. Libraries resolved
# from LOCAL_ROOT/lib are copied into <prefix>/lib with their SONAME symlink
# chains; system libraries are left to the DEB Depends list. Missing private
# libraries fail loudly with the platform prefix that was searched.
install(CODE "
    execute_process(
        COMMAND \"${Python3_EXECUTABLE}\"
                \"${CMAKE_SOURCE_DIR}/cmake/install_runtime_deps.py\"
                --prefix \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}\"
                --local-lib \"${LOCAL_ROOT}/lib\"
                --platform \"${EDGEC_PACKAGE_ARCH}\"
                --deb-arch \"${EDGEC_DEBIAN_ARCH}\"
        RESULT_VARIABLE _edgec_runtime_deps_rc)
    if(NOT _edgec_runtime_deps_rc EQUAL 0)
        message(FATAL_ERROR
            \"[EdgePackaging] runtime shared library bundling failed (rc=\${_edgec_runtime_deps_rc})\")
    endif()
")
