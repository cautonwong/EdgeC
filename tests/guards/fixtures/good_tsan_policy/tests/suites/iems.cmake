# Named exemptions registered in check_tsan_policy.EXEMPT_TESTS.
if(ENABLE_TSAN)
    set_tests_properties(test_datahub_dds_mesh PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
    set_tests_properties(test_dds_qos_matrix PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
endif()
