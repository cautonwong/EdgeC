static void handle_command_submit(app_host_server_t *srv, uint64_t id, cJSON *args) {
    (void)srv;
    (void)id;
    (void)args;
}

static void handle_secret_get(app_host_server_t *srv, uint64_t id, cJSON *args) {
    (void)srv;
    (void)id;
    (void)args;
}

int app_host_v2_dispatch(app_host_server_t *srv, uint64_t id, const char *fn, cJSON *args) {
    if (strcmp(fn, "command_submit") == 0) {
        handle_command_submit(srv, id, args);
        return 1;
    }
    if (strcmp(fn, "secret_get") == 0) {
        handle_secret_get(srv, id, args);
        return 1;
    }
    return 0;
}
