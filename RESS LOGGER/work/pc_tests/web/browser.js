// Stand-in gateway + headless Chrome: download, upload, load and delete a template with the real buttons.
const fs = require("fs"), path = require("path"), http = require("http"), assert = require("assert");
const { spawn } = require("child_process");
const page = fs.readFileSync(process.argv[2]);
const data = JSON.parse(fs.readFileSync(process.argv[3], "utf8"));
const out = path.join(process.cwd(), "run-" + Date.now());
fs.mkdirSync(path.join(out, "downloads"), { recursive: true });

const empty = () => ({ en: 0, tpl: "custom", name: "", key: "", slave: 1, ch: 0, baud: 9600, fmt: 0, poll: 5000, retry: 15000, pts: [] });
const devices = [JSON.parse(JSON.stringify(data.goodwe)), JSON.parse(JSON.stringify(data.larkin))];
while (devices.length < 16) devices.push(empty());
const store = new Map();
let nextPosted = 0;
const channel = (i) => ({ mode: 0, invert: 0, dec: i < 4 ? 2 : 0, key: (i < 4 ? "ai" : "di") + (i < 4 ? i + 1 : i - 3), label: "Input " + (i + 1), unit: "", low: 0, high: i < 4 ? 10 : 0, param: i < 4 ? 250 : 1 });
let inputs = { ch: [0, 1, 2, 3, 4, 5].map(channel) };
let counterSet = null;
const inputStatus = () => inputs.ch.map((c, i) => ({ c: i, k: c.key, n: c.label, u: c.unit, v: 1.5, on: c.mode })).filter((x) => x.on);

const server = http.createServer((req, res) => {
  let body = "";
  req.on("data", (c) => (body += c));
  req.on("end", () => {
    const url = new URL(req.url, "http://x");
    const send = (obj, code = 200) => { res.writeHead(code, { "Content-Type": "application/json" }); res.end(JSON.stringify(obj)); };
    if (url.pathname === "/") { res.writeHead(200, { "Content-Type": "text/html; charset=utf-8" }); return res.end(page); }
    if (url.pathname === "/api/config") return send({ board_id: "TEST", ip: "1", rssi: -50, mode: "m", tz: 420, fw: "t", csrf: "x" });
    if (url.pathname === "/api/status") return send({ sys: { live: false, stm_age: 1, seq: 0, epoch: 0, rssi: -50, wifi_ssid: "w", ntp: "-" }, relays: {}, io: inputStatus(), modbus: devices.map((d) => ({ name: d.name, key: d.key, enabled: !!d.en, online: false, metrics: [] })) });
    if (url.pathname === "/api/io" && req.method === "GET") return send(inputs);
    if (url.pathname === "/api/io") { inputs = JSON.parse(body); return send({ rev: 7 }); }
    if (url.pathname === "/api/io/counter") { counterSet = Object.fromEntries(new URLSearchParams(body)); return send({}); }
    if (url.pathname === "/api/modbus") return send({ rev: 1, max: 64, total: 256, types: data.types, calc: data.calc, devices });
    if (url.pathname === "/api/modbus/template") return send(data[url.searchParams.get("name")]);
    if (url.pathname === "/api/templates" && req.method === "GET") return send({ max: 16, list: [...store].map(([id, t]) => ({ id, name: JSON.parse(t).name })) });
    if (url.pathname === "/api/templates") {
      assert(req.headers["content-type"].includes("application/json"));
      const name = JSON.parse(body).name;
      let id = [...store].find(([, t]) => JSON.parse(t).name === name);
      id = id ? id[0] : nextPosted++;
      store.set(id, body);
      return send({ id });
    }
    if (url.pathname === "/api/templates/file") return send(JSON.parse(store.get(+url.searchParams.get("id"))));
    if (url.pathname === "/api/templates/delete") { assert(store.delete(+new URLSearchParams(body).get("id"))); return send({}); }
    send({ error: "?" }, 404);
  });
});

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function until(what, fn) {
  for (let i = 0; i < 100; i++) { if (await fn()) return; await sleep(100); }
  throw new Error("timed out: " + what);
}

(async () => {
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const profile = path.join(out, "profile");
  const chrome = spawn(process.env.CHROME || "C:/Program Files/Google/Chrome/Application/chrome.exe",
    ["--headless=new", "--remote-debugging-port=0", "--user-data-dir=" + profile, "--no-first-run", "--window-size=1280,1100", "about:blank"], { stdio: "ignore" });
  let ws;
  try {
    const portFile = path.join(profile, "DevToolsActivePort");
    await until("chrome start", () => fs.existsSync(portFile) && fs.readFileSync(portFile, "utf8").includes("\n"));
    const port = fs.readFileSync(portFile, "utf8").split("\n")[0];
    const target = (await (await fetch(`http://127.0.0.1:${port}/json/list`)).json()).find((t) => t.type === "page");
    ws = new WebSocket(target.webSocketDebuggerUrl);
    await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
    let seq = 0;
    const waiting = new Map(), dialogs = [], errors = [];
    const cdp = (method, params = {}) => new Promise((r, j) => { waiting.set(++seq, [r, j]); ws.send(JSON.stringify({ id: seq, method, params })); });
    ws.onmessage = (m) => {
      const msg = JSON.parse(m.data);
      if (msg.id) { const [r, j] = waiting.get(msg.id); waiting.delete(msg.id); return msg.error ? j(new Error(msg.error.message)) : r(msg.result); }
      if (msg.method === "Page.javascriptDialogOpening") { dialogs.push(msg.params.message); cdp("Page.handleJavaScriptDialog", { accept: true }); }
      if (msg.method === "Runtime.exceptionThrown") errors.push(msg.params.exceptionDetails.exception.description);
    };
    const js = async (code) => (await cdp("Runtime.evaluate", { expression: code, returnByValue: true, awaitPromise: true })).result.value;
    const upload = async (file) => {
      const doc = await cdp("DOM.getDocument");
      const node = await cdp("DOM.querySelector", { nodeId: doc.root.nodeId, selector: "#tplfile" });
      await cdp("DOM.setFileInputFiles", { nodeId: node.nodeId, files: [file] });
    };
    const options = () => js(`[].map.call(document.getElementById("tpl").options,function(o){return o.text})`);
    const shown = (sel) => js(`(function(){var e=document.querySelector('${sel}');return !!e&&e.offsetParent!==null})()`);
    const choose = (value) => js(`(function(){var s=document.getElementById("tpl");s.value="${value}";s.dispatchEvent(new Event("input",{bubbles:true}));})()`);
    const click = (sel) => js(`document.querySelector('${sel}').click()`);

    await cdp("Page.enable"); await cdp("Runtime.enable");
    await cdp("Page.setDownloadBehavior", { behavior: "allow", downloadPath: path.join(out, "downloads") });
    await cdp("Page.navigate", { url: `http://127.0.0.1:${server.address().port}/#devices` });
    await until("devices page", () => js(`!!document.getElementById("tpl")`));
    assert.strictEqual(await shown("#tplfile"), false);
    assert.strictEqual(await shown("#tpldel"), false);

    // download the first device
    await click("[data-tpldown]");
    const file = path.join(out, "downloads", "GoodWe_GW10KT-DT.json");
    await until("download", () => fs.existsSync(file));
    const saved = JSON.parse(fs.readFileSync(file, "utf8"));
    assert.strictEqual(saved.points.length, data.goodwe.pts.length);

    // upload it under another name
    saved.name = "My meter <1>";
    const mine = path.join(out, "mine.json");
    fs.writeFileSync(mine, "\uFEFF" + JSON.stringify(saved));
    await upload(mine);
    await until("upload", async () => (await options()).includes("My meter <1> (uploaded)"));
    assert.strictEqual(await js(`document.getElementById("tpl").value`), "#0");
    assert.strictEqual(await shown("#tpldel"), true);
    assert(!(await shown("#savebar")), "upload alone must not change the setup");
    await choose("larkin");
    assert.strictEqual(await shown("#tpldel"), false);

    // load it into the second device
    await click('[data-dev="1"]');
    await choose("#0");
    await click("[data-load]");
    await until("load", () => js(`!!document.getElementById("savebar")`));
    const d = await js("M.devices[1]");
    assert.strictEqual(d.pts.length, data.goodwe.pts.length);
    assert.strictEqual(d.name, "My meter <1>");
    assert.strictEqual(d.tpl, "u:My meter <1>");
    assert.strictEqual(d.key, "inv_gw_2");           // first device already uses inv_gw
    assert.strictEqual(await js(`document.getElementById("tpl").value`), "#0");
    const shot = await cdp("Page.captureScreenshot", { format: "png" });
    fs.writeFileSync(path.join(process.cwd(), "devices.png"), Buffer.from(shot.data, "base64"));

    // same file again asks before replacing; a wrong file only shows the reason
    dialogs.length = 0;
    await upload(mine);
    await until("replace question", () => dialogs.some((m) => m.startsWith("Replace the uploaded template")));
    await sleep(500);
    assert.strictEqual(store.size, 1);
    const wrong = path.join(out, "wrong.json");
    fs.writeFileSync(wrong, "name;address\nva;37\n");
    dialogs.length = 0;
    await upload(wrong);
    await until("reason", () => dialogs.some((m) => m.startsWith("The file is not valid JSON")));
    assert.strictEqual(store.size, 1);

    // delete
    await choose("#0");
    await click("[data-tpldel]");
    await until("delete", async () => !(await options()).some((o) => o.includes("(uploaded)")));
    assert.strictEqual(store.size, 0);
    assert.strictEqual(await shown("#tpldel"), false);
    assert.strictEqual(await js("M.devices[1].pts.length"), data.goodwe.pts.length);

    // board inputs: switch two on with the real controls, save, set a counter
    await js(`location.hash="#inputs"`);
    await until("inputs page", () => js(`!!document.querySelector('[data-io="0"]')`));
    const set = (i, f, value) => js(`(function(){var e=document.querySelector('[data-io="${i}"][data-f="${f}"]');e.value="${value}";e.dispatchEvent(new Event("input",{bubbles:true}));})()`);
    await set(0, "mode", 2);
    await set(0, "key", "pressure");
    await set(0, "unit", "bar");
    await set(0, "high", 16);
    await set(4, "mode", 2);
    await set(4, "param", 1000);
    await click("[data-iosave]");
    await until("save inputs", () => js(`document.getElementById("iomsg").textContent==="Saved and applied"`));
    assert.strictEqual(inputs.ch[0].mode, 2);
    assert.strictEqual(inputs.ch[0].high, 16);
    assert.strictEqual(inputs.ch[4].param, 1000);
    assert.strictEqual(await js("M.rev"), 7);   // shown on the Devices page too
    await until("live input value", () => js(`document.querySelector('[data-iov="0"]').textContent==="1.5 bar"`));
    await js(`document.getElementById("set4").value="12.5"`);
    await click('[data-ioset="4"]');
    await until("counter", () => counterSet !== null);
    assert.deepStrictEqual(counterSet, { ch: "4", value: "12.5" });
    await js(`document.querySelector('[data-iosave]').scrollIntoView({block:"end"})`);
    const card = await cdp("Page.captureScreenshot", { format: "png" });
    fs.writeFileSync(path.join(process.cwd(), "inputs.png"), Buffer.from(card.data, "base64"));
    assert.deepStrictEqual(errors, []);
    console.log("browser checks ok");
  } finally {
    if (ws) ws.close();
    chrome.kill();
    server.close();
  }
})().catch((e) => { console.error(e.stack || e); process.exit(1); });
