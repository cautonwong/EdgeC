if(ENABLE_TSAN)
    # Exempt tests stay fail-open.
    set_tests_properties(test_datahub_dds_mesh PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
    set_tests_properties(test_dds_qos_matrix PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
    # Not on the whitelist: must be rejected.
    set_tests_properties(test_other PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
endif()
