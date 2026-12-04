int clamp(iems_soc_policy_t *policy, double soc) {
    policy->soft_min_pct = soc;
    return (int)policy->hard_max_pct;
}
