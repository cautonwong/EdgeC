int clamp(double soc) {
    double soc_max_pct;
    soc_max_pct = 95.0;
    return soc > soc_max_pct;
}
