/* Fake gateway for the web page preview. Nothing here talks to a board.
 * make_preview.py puts this in front of the real page and fills in DATA. */
(function () {
  var DATA = __DATA__;
  var empty = function () { return { en: 0, tpl: "custom", name: "", key: "", slave: 1, ch: 0, baud: 9600, fmt: 0, poll: 5000, retry: 15000, pts: [] }; };
  var copy = function (o) { return JSON.parse(JSON.stringify(o)); };
  var devices = [copy(DATA.goodwe), copy(DATA.larkin)];
  devices[1].ch = 1; devices[1].slave = 1;
  while (devices.length < 16) devices.push(empty());

  var ch = function (mode, key, label, unit, low, high, param, dec, invert) {
    return { mode: mode, invert: invert || 0, dec: dec, key: key, label: label, unit: unit, low: low, high: high, param: param };
  };
  var io = { ch: [
    ch(1, "tank", "Tank level", "%", 0, 100, 250, 1),
    ch(2, "press", "Line pressure", "bar", 0, 16, 250, 2),
    ch(0, "ai3", "Analog input 3", "", 0, 10, 250, 2),
    ch(0, "ai4", "Analog input 4", "", 0, 10, 250, 2),
    ch(2, "water", "Water meter", "m3", 0, 0, 1000, 3),
    ch(1, "door", "Door contact", "", 0, 0, 1, 0, 1)
  ] };
  /* fake 4G module: starts after 4 s, bars change a little */
  var lteCfg = { link_mode: 1, apn_auto: 1, apn: "", apn_user: "", apn_auth: 0, apn_pass_set: false };
  var lteStart = Date.now();
  var lteStatus = function () {
    if (!lteCfg.link_mode) return { st: "off" };
    if (Date.now() - lteStart < 4000) return { st: "starting" };
    var rsrp = Math.round(-92 + 6 * Math.sin((Date.now() - started) / 5000));
    return { st: "ready", read: true, ok: true, bars: rsrp >= -85 ? 4 : rsrp >= -95 ? 3 : 2, rssi: -61, rsrp: rsrp, rsrq: -11, reg: 1,
             op: "Telkomsel", tech: "LTE", band: "LTE BAND 3", sim: "READY", plmn: "51010", rev: "EC200UEUAAR03A22M08" };
  };
  var rev = 7, relays = { r1: 0, r2: 1 }, pulses = 1234567, started = Date.now();

  var reply = function (body, code) {
    var json = typeof body !== "string";
    return Promise.resolve(new Response(json ? JSON.stringify(body) : body,
      { status: code || 200, headers: { "Content-Type": json ? "application/json" : "text/plain" } }));
  };
  var wave = function (base, span, period) { return base + span * Math.sin((Date.now() - started) / period); };

  /* what the logger would measure right now, per input */
  var inputStatus = function () {
    var out = [];
    io.ch.forEach(function (c, i) {
      if (!+c.mode) return;
      var v, o = { c: i, k: c.key, n: c.label, u: c.unit };
      if (i < 4) v = +(+c.low + (+c.high - +c.low) * (0.5 + 0.35 * Math.sin((Date.now() - started) / (4000 + i * 900)))).toFixed(+c.dec);
      else if (+c.mode === 2) v = +(pulses / +c.param).toFixed(+c.dec);
      else v = (Date.now() - started) % 20000 < 6000 ? 1 : 0;
      o.v = v;
      out.push(o);
    });
    return out;
  };
  setInterval(function () { pulses += 3; }, 1000);

  var status = function () {
    return {
      sys: { fw: "0.1.0", board_id: "RESS-PREVIEW01", wifi_ssid: "Preview-WiFi", rssi: -58, ip: "192.168.1.50", mqtt: true,
             mqtt_srv: "broker.example.com:1883", ntp: new Date().toISOString().slice(0, 19).replace("T", " "),
             seq: 128, epoch: Math.floor(Date.now() / 1000) - 20, stm_age: 1, live: true },
      lte: lteStatus(),
      relays: relays,
      io: inputStatus(),
      modbus: devices.map(function (d, i) {
        var metrics = [];
        if (+d.en) d.pts.slice(0, 8).forEach(function (p, n) { metrics.push({ k: p[2], v: +wave(100 + n * 10 + i, 3, 2500 + n * 300).toFixed(1) }); });
        return { name: d.name, key: d.key, enabled: !!+d.en, online: !!+d.en, metrics: metrics };
      })
    };
  };

  var body = function (opt) {
    var b = opt && opt.body;
    if (b && typeof b === "object" && b.constructor && b.constructor.name === "URLSearchParams") return Object.fromEntries(b);
    return b;
  };

  window.fetch = function (url, opt) {
    opt = opt || {};
    var u = new URL(url, "http://preview"), p = u.pathname, post = (opt.method || "GET") === "POST";
    if (p === "/api/config") return reply({ fw: "0.1.0", ip: "192.168.1.50", rssi: -58, mode: "AP + Station (Connected)", wifi_ssid: "Preview-WiFi",
      mqtt_server: "broker.example.com", mqtt_port: 1883, board_id: "RESS-PREVIEW01", mqtt_user: "", send_interval: 1, tz: 420,
      topic_telemetry: "ress/RESS-PREVIEW01/telemetry", topic_status: "ress/RESS-PREVIEW01/status", topic_cmd: "ress/RESS-PREVIEW01/cmd",
      ota_manifest_url: "", wifi_pass_set: true, mqtt_pass_set: false, csrf: "preview",
      link_mode: lteCfg.link_mode, apn_auto: lteCfg.apn_auto, apn: lteCfg.apn, apn_user: lteCfg.apn_user, apn_auth: lteCfg.apn_auth, apn_pass_set: lteCfg.apn_pass_set });
    if (p === "/api/lte" && post) {
      var d = body(opt);
      if (+d.apn_auto === 0 && !d.apn) return reply("Type the APN, or choose Auto", 400);
      lteCfg = { link_mode: +d.link_mode, apn_auto: +d.apn_auto, apn: d.apn, apn_user: d.apn_user, apn_auth: +d.apn_auth, apn_pass_set: !!d.apn_pass };
      lteStart = Date.now();
      return reply({ ok: true });
    }
    if (p === "/api/status") return reply(status());
    if (p === "/api/modbus") return reply({ rev: rev, max: 64, total: 256, types: DATA.types, calc: DATA.calc, devices: devices });
    if (p === "/api/modbus/template") return reply(copy(DATA[u.searchParams.get("name")] || DATA.custom));
    if (p === "/api/templates" && !post) return reply({ max: 16, list: [] });
    if (p === "/api/io" && !post) return reply(io);
    if (p === "/api/io" && post) {
      var next = JSON.parse(body(opt));
      for (var i = 0; i < next.ch.length; i++) {
        var c = next.ch[i];
        if (+c.mode && !/^[a-z][a-z0-9_]{0,11}$/.test(c.key)) return reply("Rejected: " + IO_NAME(i) + ": the key must be a-z, 0-9 or _, starting with a letter", 400);
        if (c.low === null || c.high === null || c.param === null) return reply("A field is empty or not a number", 400);
      }
      io = next; rev++;
      return reply({ rev: rev });
    }
    if (p === "/api/io/counter") {
      var f = body(opt), v = Number(f.value), c4 = io.ch[+f.ch];
      if (!c4 || +c4.mode !== 2 || !(v >= 0)) return reply("Enter a number of 0 or more for a saved counter input", 400);
      pulses = Math.round(v * +c4.param);
      return reply("Counter set");
    }
    if (p === "/modbus" && post) { devices = JSON.parse(body(opt)).devices; rev++; return reply("Saved and applied"); }
    if (p === "/relay") { var r = body(opt); relays["r" + r.ch] = +r.st; return reply({ status: "ok" }); }
    if (p === "/api/modbus/test") return reply("Preview only: no device is connected", 504);
    if (p === "/api/ntp-sync") return reply({ message: "Preview only" });
    if (p === "/api/wifi-scan") return reply([{ ssid: "Preview-WiFi", rssi: -58, secure: true, channel: 6 }]);
    return reply("Not available in the preview", 404);
  };
  function IO_NAME(i) { return i < 4 ? "AI" + (i + 1) : "DI" + (i - 3); }

  var bar = document.createElement("div");
  bar.textContent = "PREVIEW: fake data, nothing is sent to a board. Reload the page to reset.";
  bar.style.cssText = "position:fixed;left:0;right:0;bottom:0;z-index:9;background:#8a5a00;color:#fff;font:12px system-ui;text-align:center;padding:3px";
  document.addEventListener("DOMContentLoaded", function () { document.body.appendChild(bar); });
})();
