static int _safe_relative(const char *path) { (void)path; return 1; }
static int _within_root(const char *root, const char *target) { (void)root; (void)target; return 1; }
static int _resolve_history_db(const char *root, const char *rel, char *out, size_t cap) {
    (void)root; (void)rel; (void)out; (void)cap;
    return 0;
}
static int _vendor_set_method(void *ctx, const char *const *args, size_t n, char *out, size_t os) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)ctx;
    (void)args; (void)n; (void)out; (void)os;
    if (!svc || !svc->write_enable) return -1;
    return 0;
}
int iems_opcua_service_start(iems_opcua_service_t *svc) {
    if (svc->write_enable && opcua_server_add_method(svc->server, "ua_set_function", 3,
                                                     _vendor_set_method, svc) != 0) return -1;
    return 0;
}
int iems_opcua_service_create(const iems_opcua_service_deps_t *deps, iems_opcua_service_t **out) {
    iems_opcua_service_t *svc = *out;
    char resolved[512];
    if (_resolve_history_db(deps->config_dir, svc->history_db, resolved, sizeof(resolved)) != 0)
        return -1;
    return 0;
}
