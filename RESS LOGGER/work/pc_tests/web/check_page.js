// Runs the web page script with a stand-in DOM and clicks through the device actions.
const fs = require("fs"), vm = require("vm"), assert = require("assert");
const html = fs.readFileSync(process.argv[2], "utf8");
const src = html.match(/<script>([\s\S]*)<\/script>/)[1];

const els = {}, handlers = {}, alerts = [];
function el(id) { return els[id] || (els[id] = { id, innerHTML: "", textContent: "", value: "", dataset: {}, style: {}, insertAdjacentHTML(_, h) { this.innerHTML += h; }, classList: { toggle() {}, contains() { return false; } } }); }
let posted = null;
const ctx = {
  console, URLSearchParams, setTimeout() {}, setInterval() {},
  alert: (m) => alerts.push(m), confirm: () => true,
  localStorage: { getItem() { return null; }, setItem() {} },
  location: { hash: "#devices", pathname: "/" },
  window: { addEventListener() {} },
  document: { getElementById: el, documentElement: { dataset: {} }, addEventListener(t, f) { handlers[t] = f; }, querySelectorAll() { return []; } },
  fetch(url, opt) { if (url === "/modbus") posted = JSON.parse(opt.body); return new Promise(() => {}); },
};
vm.createContext(ctx);
vm.runInContext(src, ctx);
const run = (code) => vm.runInContext(code, ctx);
const click = (dataset) => { const t = { dataset, id: "", closest() { return t; } }; handlers.click({ target: t }); };

const point = (k) => [1, 1, k, k, "", 3, 0, 1, 0, 1, 0, 0, 0, 0, 0, -1, -1, -1];
const device = (name, key, n, en) => ({ en, tpl: "larkin", name, key, slave: 1, ch: 0, baud: 9600, fmt: 2, poll: 1000, retry: 5000, pts: Array.from({ length: n }, (_, i) => point("p" + i)) });
const empty = () => ({ en: 0, tpl: "", name: "", key: "", slave: 1, ch: 0, baud: 9600, fmt: 0, poll: 5000, retry: 15000, pts: [] });
const devices = [device("GoodWe", "inv_gw", 41, 1), device("Larkin power meter", "meter_lk", 30, 1), device("Device 3", "dev_3", 1, 0)];
while (devices.length < 16) devices.push(empty());
ctx.data = { rev: 3, max: 64, total: 256, types: ["U16"], calc: ["Linear"], devices };
run('C={board_id:"B"};M=data;render();');
const view = () => el("view").innerHTML;
const tabs = () => (view().match(/data-dev="/g) || []).length;

assert.strictEqual(tabs(), 3);
assert(view().includes("3 of 16 devices &middot; 72 of 256 points"));

click({ newdev: "1" });
assert.strictEqual(tabs(), 4);
assert.strictEqual(run("dev"), 3);
let d = run("M.devices[3]");
assert.strictEqual(d.name, "Device 4"); assert.strictEqual(d.key, "dev_4"); assert.strictEqual(d.slave, 2); assert.strictEqual(d.pts.length, 1);

// template on the new device: same model as device 2, so key and name must change
run('loadTemplate(' + JSON.stringify(device("Larkin power meter", "meter_lk", 30, 1)) + ')');
d = run("M.devices[3]");
assert.strictEqual(d.key, "meter_lk_2"); assert.strictEqual(d.name, "Larkin power meter 4");

// fill all 16 slots
for (let i = 4; i < 16; i++) click({ newdev: "1" });
assert.strictEqual(tabs(), 16);
assert(/data-newdev="1" disabled/.test(view()));
assert.strictEqual(new Set(run("M.devices.map(function(x){return x.key;})")).size, 16);
assert(run("M.devices.every(function(x){return x.key.length<=12&&x.name.length<=24;})"));

// remove one, its slot is used again
run("dev=5"); click({ rmdev: "1" });
assert.strictEqual(tabs(), 15);
click({ newdev: "1" });
assert.strictEqual(run("dev"), 5);

// 256 point limit
let total = run("pointTotal()");
run("M.devices[5].pts=[]; while(M.devices[5].pts.length<" + (256 - (total - 1)) + ")M.devices[5].pts.push(newPoint(M.devices[5].pts.length+1)); render();");
assert.strictEqual(run("pointTotal()"), 256);
assert(/data-add="1" disabled/.test(view()) && /data-newdev="1" disabled/.test(view()));
alerts.length = 0;
run("dev=3; render()");        // 30 points here, the template below has 82
run('loadTemplate({en:1,tpl:"goodwe",name:"x",key:"y",slave:1,ch:0,baud:9600,fmt:0,poll:5000,retry:15000,pts:M.devices[0].pts.concat(M.devices[0].pts)})');
assert(alerts[0].includes("at most 256"));

// every device removed: the page still works
for (let i = 0; i < 16; i++) run("M.devices[" + i + "]=emptyDevice()");
run("render()");
assert.strictEqual(tabs(), 0); assert(view().includes("+ Add device"));
click({ newdev: "1" });
assert.strictEqual(tabs(), 1);

// save always posts all 16 slots
el("savemsg");
click({ save: "1" });
assert.strictEqual(posted.devices.length, 16);
assert.strictEqual(posted.devices[0].en, 1); assert.strictEqual(posted.devices[1].pts.length, 0);

// dashboard hides empty slots and keeps configured but disabled devices
ctx.status = { sys: { live: true, stm_age: 1, seq: 1, rssi: -50, wifi_ssid: "w" }, relays: {}, modbus: ["GoodWe", "Larkin", "Device 3"].concat(Array(13).fill("")).map((name, i) => ({ name, key: "k", enabled: i < 2, online: i < 2, metrics: [] })) };
const dash = run("S=status; dashboard()");
assert.strictEqual((dash.match(/class="card"><div class="row"><h2>/g) || []).length, 3);
// settings page: the zone is shown and sent with the other settings
const cfg = { ip: "1", rssi: -50, mode: "m", board_id: "B", tz: 420, send_interval: 1, csrf: "x" };
ctx.cfg = cfg;
const page = run("C=cfg; settings()");
assert(page.includes('<option value="420" selected>UTC+07:00</option>'));
assert(page.includes('<option value="-210">UTC-03:30</option>') && page.includes('<option value="345">UTC+05:45</option>'));
let sent = null;
ctx.fetch = (url, opt) => { sent = [url, opt.body.toString()]; return new Promise(() => {}); };
ctx.document.querySelectorAll = (q) => { assert(q.includes("select[name]")); return [{ name: "tz", value: "480", checkValidity: () => true }]; };
click({ settings: "1" });
assert.deepStrictEqual(sent, ["/settings", "tz=480"]);
// board inputs: the fields follow the mode, and numbers are posted as numbers
const off = () => ({ mode: 0, invert: 0, dec: 0, key: "k", label: "l", unit: "", low: 0, high: 10, param: 250 });
ctx.io = { ch: [0, 1, 2, 3, 4, 5].map(off) };
ctx.location.hash = "#inputs";
run("IO=io;ioDirty=false;M=data;dev=0;render()");
// the inputs are fixed on the board: always shown, analog and digital apart, no tabs
assert(view().includes("Analog inputs") && view().includes("Digital inputs"));
assert.strictEqual((view().match(/class="card io an"/g) || []).length, 4);
assert.strictEqual((view().match(/class="card io dg"/g) || []).length, 2);
assert(view().includes("<h1>Analog-Digital</h1>") && !view().includes("Connection"));
assert(!view().includes('data-f="key"'));
const type = (io, f, value) => handlers.input({ target: { id: "", type: "text", value, dataset: { io: String(io), f } } });
type(1, "mode", "2");
assert(view().includes('data-io="1" data-f="param"') && view().includes("Value at 4 mA"));
type(4, "mode", "2");
assert(view().includes("Pulses per unit") && view().includes('data-ioset="4"'));
type(1, "high", "16");
type(4, "param", "");
alerts.length = 0;
click({ ioset: "4" });
assert(alerts[0].includes("Save the inputs first"));
let body = null;
ctx.fetch = (url, opt) => { if (url === "/api/io") body = JSON.parse(opt.body); return new Promise(() => {}); };
click({ iosave: "1" });
assert.strictEqual(body.ch[1].mode, 2);
assert.strictEqual(body.ch[1].high, 16);
assert.strictEqual(body.ch[4].param, null);          // an empty box is refused by the gateway
assert.strictEqual(body.ch[0].param, 250);

// dashboard: every input in use, "-" without a value
ctx.status.io = [{ c: 0, k: "tank", n: "Tank", u: "%", v: 0 }, { c: 1, k: "press", n: "", u: "bar" }];
const inputs = run("S=status; inputsCard()");
assert(inputs.includes("<span>Tank</span><b>0 %</b>") && inputs.includes("<span>press</span><b>-</b>"));
ctx.location.hash = "#devices";
run("render()");
assert(view().includes("Connection") && !view().includes("Analog inputs") && !view().includes('data-io='));   // Devices stays Modbus only
// 4G / LTE page: link mode, live signal, manual APN fields, saving without restart
ctx.location.hash = "#lte";
const lteCfg = { ip: "1", rssi: -50, mode: "m", board_id: "B", link_mode: 1, apn_auto: 1, apn: "", apn_user: "", apn_auth: 0, apn_pass_set: false, csrf: "x" };
ctx.lteCfg = lteCfg;
ctx.status = { sys: {}, lte: { st: "off" } };
run("C=lteCfg;S=status;render()");
assert(view().includes("<h1>4G / LTE</h1>") && view().includes('<option value="1" selected>Wi-Fi first, 4G as failover</option>'));
assert(view().includes("switched off") && view().includes('id="apnman" hidden'));            // Wi-Fi first, but the module reports off
assert(run("page()") === "lte");
const live = (l) => { ctx.status.lte = l; return run("S=status;lteLive()"); };
assert(live({ st: "starting" }).includes("Module starting"));
assert(live({ st: "failed" }).includes("No answer from the module"));
const ready = { st: "ready", read: true, ok: true, bars: 3, rssi: -61, rsrp: -91, rsrq: -13, reg: 1, op: "Telkomsel", tech: "LTE", band: "LTE BAND 3", sim: "READY", plmn: "51010", rev: "R1" };
const html3 = live(ready);
assert(html3.includes("Registered") && html3.includes("Good") && html3.includes("-91 dBm (RSRP)") && html3.includes("Telkomsel"));
assert.strictEqual((html3.match(/<i class="on">/g) || []).length, 3);
assert(live(Object.assign({}, ready, { ok: false, reg: 2, bars: 0, rsrp: undefined })).includes("Not registered"));
// the header chip follows the status
ctx.status.lte = ready; run("S=status;lteChip()");
assert(el("lte").innerHTML.includes("Telkomsel") && el("lte").hidden === false);
ctx.status.lte = { st: "off" }; run("S=status;lteChip()");
assert.strictEqual(el("lte").hidden, true);
// Manual shows the APN fields; saving posts all values to /api/lte
el("apnman"); el("ltemsg");
handlers.input({ target: { id: "", type: "text", value: "0", dataset: { lte: "apn_auto" } } });
assert.strictEqual(el("apnman").hidden, false);
handlers.input({ target: { id: "", type: "text", value: "1", dataset: { lte: "apn_auto" } } });
assert.strictEqual(el("apnman").hidden, true);
const fields = { link_mode: "2", apn_auto: "0", apn: "internet", apn_user: "", apn_pass: "", apn_auth: "1" };
ctx.document.querySelectorAll = () => Object.keys(fields).map((k) => ({ dataset: { lte: k }, value: fields[k] }));
let lteBody = null;
ctx.fetch = (url, opt) => { if (url === "/api/lte") lteBody = opt.body.toString(); return new Promise(() => {}); };
click({ ltesave: "1" });
assert.strictEqual(lteBody, "link_mode=2&apn_auto=0&apn=internet&apn_user=&apn_pass=&apn_auth=1");

console.log("web page checks ok");
