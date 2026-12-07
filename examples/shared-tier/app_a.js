var tickCount = 0;

function app_on_event(event) {
  if (event.kind === "tick") {
    tickCount += 1;
    edgeos.log("info", "app_a heartbeat tick=" + tickCount + " now_ms=" + edgeos.now());
  } else if (event.kind === "fault") {
    throw new Error("app_a injected fault");
  } else if (event.kind === "app_will_stop") {
    edgeos.log("info", "app_a stopping after " + tickCount + " ticks");
  }
}
