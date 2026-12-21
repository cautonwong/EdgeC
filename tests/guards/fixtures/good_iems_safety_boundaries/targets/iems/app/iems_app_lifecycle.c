void read_fire(iems_app_t *app) { (void)app->site.fire_input_tags; }
void _fire_tick(iems_app_t *app) { iems_fire_interlock_tick(app); }
void shutdown_order(iems_app_t *app) {
    iems_vendor_control_stop(app->vendor);
    if (app->orch) bus_orchestrator_destroy(app->orch);
    iems_vendor_control_destroy(app->vendor);
}
