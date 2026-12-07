var tickCount = 0;

function app_on_event(event) {
  if (event.kind === "tick") {
    tickCount += 1;
    if (tickCount === 1) {
      var value = edgeos.point_read(7);
      edgeos.log("info", "quickjs point_read handle=7 value=" + value);
    }
    var now = edgeos.now();
    edgeos.log("info", "quickjs heartbeat tick=" + tickCount + " now_ms=" + now);
  } else if (event.kind === "app_will_stop") {
    edgeos.log("info", "quickjs stopping");
  }
}
