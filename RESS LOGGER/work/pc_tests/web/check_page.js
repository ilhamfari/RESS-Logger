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
assert(view().includes("<h1>4G / LTE</h1>") && view().includes('href="#links"') && !view().includes("Link mode"));
assert(view().includes("switched off") && view().includes('id="apnman" hidden'));            // the module reports off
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
const fields = { apn_auto: "0", apn: "internet", apn_user: "", apn_pass: "", apn_auth: "1" };
ctx.document.querySelectorAll = () => Object.keys(fields).map((k) => ({ dataset: { lte: k }, value: fields[k] }));
let lteBody = null;
ctx.fetch = (url, opt) => { if (url === "/api/lte") lteBody = opt.body.toString(); return new Promise(() => {}); };
click({ ltesave: "1" });
assert.strictEqual(lteBody, "apn_auto=0&apn=internet&apn_user=&apn_pass=&apn_auth=1");

// Ethernet page: status from the STM32, DHCP with a fixed address as backup, saving
ctx.location.hash = "#ethernet";
ctx.status = { sys: {}, lte: { st: "off" } };
const eth = { ok: true, st: 3, link: true, fallback: false, mode: 0, ip: "192.168.1.77", mask: "255.255.255.0", gw: "192.168.1.1",
  dns: "192.168.1.1", set_ip: "0.0.0.0", set_mask: "0.0.0.0", set_gw: "0.0.0.0", set_dns: "0.0.0.0", mac: "02520A0B0C0D" };
ctx.ethData = eth;
run("C=lteCfg;S=status;ETH=ethData;render()");
assert(run("page()") === "ethernet" && view().includes("<h1>Ethernet</h1>"));
assert(view().includes("Connected (DHCP)") && view().includes("192.168.1.77") && view().includes("02:52:0A:0B:0C:0D"));
assert(view().includes('data-eth="ip" maxlength="15" placeholder="192.168.1.50"') && !view().includes('value="0.0.0.0"'));   // "none" shows as empty
assert(view().includes('<option value="0" selected>Automatic (DHCP), fixed address as backup</option>'));
// no cable, router silent with the fixed address in use, no chip
const ethLive = (e) => { ctx.ethData = Object.assign({}, eth, e); return run("ETH=ethData;ethLive()"); };
assert(ethLive({ st: 1, link: false }).includes("No cable") && ethLive({ st: 1, link: false }).includes("not connected"));
assert(ethLive({ st: 4, fallback: true }).includes("fixed address below is used") && ethLive({ st: 4 }).includes("Connected (fixed address)"));
assert(ethLive({ st: 0 }).includes("No Ethernet chip found"));
assert(ethLive({ st: 2 }).includes("Waiting for the router"));
// the header chip shows the ESP32's own Ethernet address (the one to open), not the STM32 chip's
ctx.status.eth = { st: 3, ip: "192.168.1.77" }; ctx.status.sys = Object.assign({}, ctx.status.sys, { eth_ip: "192.168.1.101" });
run("S=status;ethChip()");
assert(el("eth").textContent === "ETH 192.168.1.101" && el("eth").hidden === false);
ctx.status.sys = Object.assign({}, ctx.status.sys, { eth_ip: "" }); run("S=status;ethChip()");
assert.strictEqual(el("eth").hidden, true);
// saving posts all four boxes
el("ethmsg");
handlers.input({ target: { id: "", type: "text", value: "1", dataset: { eth: "mode" } } });
assert.strictEqual(el("ethmsg").textContent, "Unsaved changes");
const ethFields = { mode: "1", ip: "192.168.1.50", mask: "255.255.255.0", gw: "192.168.1.1", dns: "" };
ctx.document.querySelectorAll = () => Object.keys(ethFields).map((k) => ({ dataset: { eth: k }, value: ethFields[k] }));
let ethBody = null;
ctx.fetch = (url, opt) => { if (url === "/api/ethernet") ethBody = opt.body.toString(); return new Promise(() => {}); };
click({ ethsave: "1" });
assert.strictEqual(ethBody, "mode=1&ip=192.168.1.50&mask=255.255.255.0&gw=192.168.1.1&dns=");

// the gateway's own address (the web page and MQTT): its own form, its own save, apart from the logger chip
ctx.status = { sys: { eth_ip: "192.168.1.101", eth_dhcp: true }, lte: { st: "off" } };
ctx.ethData = Object.assign({}, eth, { esp: { mode: 1, ip: "192.168.1.60", mask: "255.255.255.0", gw: "192.168.1.1", dns: "" } });
run("C=lteCfg;S=status;ETH=ethData;render()");
assert(view().includes("Gateway address (web page and MQTT)") && view().includes("Logger chip address") && view().includes("Logger chip status"));
assert(view().includes("192.168.1.101") && view().includes('data-ee="ip"') && view().includes('value="192.168.1.60"'));
assert(view().includes('<option value="1" selected>Fixed address</option>') && view().includes("open the new address"));
handlers.input({ target: { id: "", type: "text", value: "1", dataset: { ee: "mode" } } });
assert.strictEqual(el("eemsg").textContent, "Unsaved changes");
const eeFields = { mode: "0", ip: "", mask: "", gw: "", dns: "" };
ctx.document.querySelectorAll = () => Object.keys(eeFields).map((k) => ({ dataset: { ee: k }, value: eeFields[k] }));
let eeBody = null;
ctx.fetch = (url, opt) => { if (url === "/api/ethesp") eeBody = opt.body.toString(); return new Promise(() => {}); };
click({ eesave: "1" });
assert.strictEqual(eeBody, "mode=0&ip=&mask=&gw=&dns=");

// Connection card on the dashboard: which links are up, with their addresses
ctx.location.hash = "#dashboard";
const sys = (o) => Object.assign({ fw: "1", board_id: "B", wifi_ssid: "Plant", rssi: -60, ip: "192.168.1.20", wifi_on: true, wifi_up: true,
  wifi_ip: "192.168.1.20", ap_ip: "192.168.4.1", ap_clients: 1, mqtt: true, mqtt_srv: "b:1", seq: 1, epoch: 0, stm_age: 1 }, o);
const card = (sy, extra) => { ctx.status = Object.assign({ sys: sy, modbus: [], relays: {}, io: [] }, extra); return run("S=status;connectionCard()"); };
let c1 = card(sys({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", eth_dhcp: true }), { eth: { st: 3, ip: "192.168.1.77" }, lte: { st: "off" } });
assert(c1.includes("192.168.1.20") && c1.includes("192.168.1.101") && c1.includes("logger chip 192.168.1.77") && c1.includes("192.168.4.1"));
assert(c1.includes("1 connected") && c1.includes("(DHCP)") && c1.includes(">Ethernet<") && c1.includes("Ethernet is used first"));
// only a cable, no Wi-Fi: data goes out over Ethernet
let c0 = card(sys({ wifi_up: false, wifi_ip: "", via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", eth_dhcp: false }), { eth: { st: 3, ip: "192.168.1.77" }, lte: { st: "off" } });
assert(c0.includes("Not connected") && c0.includes("(fixed)") && !c0.includes("nothing connected"));
// address but the router does not answer yet
let cw = card(sys({ via: "Wi-Fi", eth_up: false, eth_ip: "192.168.1.101" }), { eth: { st: 3, ip: "192.168.1.77" }, lte: { st: "off" } });
assert(cw.includes("No answer from the router") && cw.includes(">Wi-Fi<"));
let c2 = card(sys({ wifi_on: false, wifi_up: false, wifi_ip: "", mqtt: false, via: "none" }), { lte: { st: "off" } });
assert(c2.includes("switched off in Settings") && c2.includes("nothing connected") && c2.includes("no report from the logger"));
let c3 = card(sys({ wifi_up: false, wifi_ip: "", mqtt: false }), { eth: { st: 1, ip: "0.0.0.0" }, lte: { st: "ready", ok: true, op: "Telkomsel" } });
assert(c3.includes("Not connected") && c3.includes("No cable") && c3.includes("Telkomsel") && c3.includes("nothing connected"));
// Ethernet paused because there is no internet behind the cable
let cp = card(sys({ via: "Wi-Fi", eth_up: false, eth_ip: "192.168.1.101", eth_hold: 480, eth_why: 2 }), { eth: { st: 3, ip: "192.168.1.77" }, lte: { st: "off" } });
assert(cp.includes("Paused") && cp.includes("no internet through the cable") && cp.includes("back in 8 min"));
let cq = card(sys({ via: "Wi-Fi", eth_up: false, eth_ip: "192.168.1.101", eth_hold: 40, eth_why: 1 }), { eth: { st: 3, ip: "192.168.1.77" }, lte: { st: "off" } });
assert(cq.includes("the router did not answer") && cq.includes("back in 40 s"));
// Settings only points to the Links page
ctx.location.hash = "#settings";
run("C={ip:'1',rssi:-50,mode:'m',board_id:'B',wifi_on:true,tz:0,wifi_ssid:'x',csrf:'x'};render()");
assert(view().includes('href="#links"') && !view().includes('data-wifi="1"'));
// Links: Ethernet always on and first, a switch each for Wi-Fi and 4G, the link in use marked
ctx.location.hash = "#links";
const linksStatus = (o, l) => { ctx.status = { sys: sys(o), eth: { st: 3, ip: "192.168.1.77" }, lte: l || { st: "off" }, modbus: [], relays: {}, io: [] }; run("C={ip:'1',rssi:-50,mode:'m',board_id:'B',wifi_on:true,tz:0,wifi_ssid:'x',csrf:'x'};S=status;render()"); return view(); };
let lk = linksStatus({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", eth_dhcp: true, lte_on: false });
assert(lk.includes("<h1>Links</h1>") && lk.includes("always on") && lk.includes('data-wifi="1"') && lk.includes('data-lte4g="1"'));
assert(lk.indexOf("<td>Ethernet</td>") > 0 && lk.indexOf("<td>Ethernet</td>") < lk.indexOf("<td>Wi-Fi</td>") && lk.indexOf("<td>Wi-Fi</td>") < lk.indexOf("<td>4G</td>"));
assert.strictEqual((lk.match(/In use/g) || []).length, 1);
assert(lk.indexOf("In use") < lk.indexOf("<td>Wi-Fi</td>") && lk.includes("192.168.1.101") && !lk.includes('data-eth'));
let lw = linksStatus({ via: "Wi-Fi", eth_up: false, eth_ip: "", eth_hold: 0, lte_on: true }, { st: "ready", ok: true, op: "Telkomsel", read: true });
assert(lw.indexOf("In use") > lw.indexOf("<td>Wi-Fi</td>") && lw.indexOf("In use") < lw.indexOf("<td>4G</td>") && lw.includes("Telkomsel") && lw.includes("Registered"));
assert(lw.includes('aria-checked="true"') && lw.includes("data over 4G is not built yet"));
let lo = linksStatus({ via: "none", wifi_on: false, wifi_up: false, wifi_ip: "", lte_on: false });
assert(lo.includes("OFF") && !lo.includes("In use"));
// the Wi-Fi switch and the 4G switch
linksStatus({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", lte_on: false });
let wifiBody = null, lteSwBody = null;
ctx.fetch = (url, opt) => { if (url === "/api/wifi") wifiBody = opt.body.toString(); if (url === "/api/link4g") lteSwBody = opt.body.toString(); return Promise.resolve({ ok: true }); };
click({ wifi: "1" });
assert.strictEqual(wifiBody, "on=0");
click({ lte4g: "1" });
assert.strictEqual(lteSwBody, "on=1");

// order: Wi-Fi before 4G by default; 4G first when set; arrows only while 4G is on; Edit buttons; own name shown
let lx = linksStatus({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", lte_on: true, lte_first: false, host: "ress-rb1.local", ap_ssid: "RESS_RB1" });
assert(lx.indexOf("<td>Wi-Fi</td>") < lx.indexOf("<td>4G</td>") && !lx.includes("disabled") && lx.includes('data-go="ethernet"') && lx.includes('data-go="wifi"') && lx.includes(">Configure<") && lx.includes("<th>Priority</th>") && lx.includes('data-go="lte"'));
assert(lx.includes("http://ress-rb1.local") && lx.includes("RESS_RB1"));
assert.strictEqual((lx.match(/data-lorder="1"/g) || []).length, 2);   /* both arrows swap the two: 4G first */
let ly = linksStatus({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", lte_on: true, lte_first: true });
assert((ly.match(/data-lorder="0"/g) || []).length === 2);
assert(ly.indexOf("<td>4G</td>") < ly.indexOf("<td>Wi-Fi</td>") && ly.indexOf("<td>Ethernet</td>") < ly.indexOf("<td>4G</td>"));
let lz = linksStatus({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", lte_on: false, lte_first: true });
assert(lz.indexOf("<td>Wi-Fi</td>") < lz.indexOf("<td>4G</td>") && (lz.match(/data-lorder="[01]" title="Switch 4G on to change the order" disabled/g) || []).length === 2);
// the arrow sends the wanted order; Edit goes to the page
linksStatus({ via: "Ethernet", eth_up: true, eth_ip: "192.168.1.101", lte_on: true, lte_first: false });
let ordBody = null;
ctx.fetch = (url, opt) => { if (url === "/api/linkorder") ordBody = opt.body.toString(); return Promise.resolve({ ok: true }); };
click({ lorder: "1" });
assert.strictEqual(ordBody, "lte_first=1");
click({ go: "ethernet" });
assert.strictEqual(ctx.location.hash, "ethernet");
// the dashboard shows the name of this gateway
ctx.status = { sys: sys({ host: "ress-rb1.local" }), modbus: [], relays: {}, io: [] };
assert(run("S=status;ipList(S.sys)").includes("http://ress-rb1.local") && !run("S=status;ipList(S.sys)").includes("ress-gateway"));

// sidebar: Ethernet, 4G and Wi-Fi are reached from Links, not from the sidebar
const nav = () => el("nav").innerHTML;
for (const hash of ["#links", "#ethernet", "#lte", "#wifi"]) {
  ctx.location.hash = hash;
  run("C={ip:'1',rssi:-50,mode:'m',board_id:'B',wifi_on:true,tz:0,wifi_ssid:'x',csrf:'x'};render()");
  assert(!nav().includes('href="#ethernet"') && !nav().includes('href="#lte"') && !nav().includes('href="#wifi"'), hash);
  assert(nav().includes('href="#links" class="on"'), hash + " keeps Links lit");
  assert(["Dashboard", "Devices", "Analog-Digital", "Links", "Settings", "System"].every((n) => nav().includes(n)));
}
ctx.location.hash = "#ethernet"; run("render()");
assert(view().includes('class="back" href="#links"') && el("title").textContent === "Links / Ethernet");
ctx.location.hash = "#lte"; run("render()");
assert(view().includes('class="back" href="#links"') && el("title").textContent === "Links / 4G LTE");
// the Wi-Fi page: status, scan, name and password, one save button; Settings has no Wi-Fi form any more
ctx.location.hash = "#wifi";
ctx.status = { sys: sys({ wifi_up: true, wifi_ssid: "Plant", wifi_ip: "192.168.1.20", rssi: -60 }), modbus: [], relays: {}, io: [] };
run("C={ip:'1',rssi:-50,mode:'m',board_id:'B',wifi_on:true,tz:0,wifi_ssid:'Plant',wifi_pass_set:true,csrf:'x'};S=status;render()");
let wp = view();
assert(wp.includes("Wi-Fi to the router") && wp.includes('class="back"') && wp.includes('name="wifi_ssid"') && wp.includes('name="wifi_pass"') && wp.includes('data-scan="1"') && wp.includes('data-wifisave="1"'));
assert(wp.includes("Connected") && wp.includes("192.168.1.20") && wp.includes("-60 dBm") && wp.includes('data-wifi="1"') && wp.includes("leave empty to keep current"));
assert.strictEqual(el("title").textContent, "Links / Wi-Fi");
ctx.location.hash = "#settings";
run("render()");
assert(!view().includes("wifi_ssid") && !view().includes("wifi_pass") && view().includes('href="#links"') && view().includes("mqtt_server"));
// saving the Wi-Fi settings posts the two boxes to /api/wifisave and keeps the page
ctx.location.hash = "#wifi"; run("render()");
let wifiSave = null;
ctx.fetch = (url, opt) => { if (url === "/api/wifisave") wifiSave = opt.body.toString(); return Promise.resolve({ ok: true, json: () => Promise.resolve({ ok: true }) }); };
const boxes = [{ name: "wifi_ssid", value: "NewNet" }, { name: "wifi_pass", value: "secret123" }];
ctx.document.querySelectorAll = () => boxes;
click({ wifisave: "1" });
assert.strictEqual(wifiSave, "wifi_ssid=NewNet&wifi_pass=secret123");

console.log("web page checks ok");
