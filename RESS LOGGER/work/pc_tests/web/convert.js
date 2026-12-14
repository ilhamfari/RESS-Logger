// Page functions against the real built-in templates: file -> device must give the same values.
const fs = require("fs"), vm = require("vm"), assert = require("assert");
const src = fs.readFileSync(process.argv[2], "utf8").match(/<script>([\s\S]*)<\/script>/)[1];
const data = JSON.parse(fs.readFileSync(process.argv[3], "utf8"));
const ctx = {
  console, URLSearchParams, setTimeout() {}, setInterval() {},
  localStorage: { getItem() { return null; }, setItem() {} },
  location: { hash: "", pathname: "/" }, window: { addEventListener() {} },
  document: { getElementById: () => ({ dataset: {}, style: {} }), documentElement: { dataset: {} }, addEventListener() {}, querySelectorAll() { return []; } },
  fetch() { return new Promise(() => {}); },
};
vm.createContext(ctx);
vm.runInContext(src, ctx);
ctx.M = { max: 64, total: 256, types: data.types, calc: data.calc, devices: [] };
const plain = (x) => JSON.parse(JSON.stringify(x));
const round = (pts) => pts.map((p) => p.map((v, i) => (i === 9 || i === 10 ? Number(Number(v).toPrecision(7)) : v)));
const convert = (d) => {
  const file = ctx.templateText(ctx.toTemplate(d));
  return [file, plain(ctx.fromTemplate(JSON.parse(file)))];
};

for (const name of ["goodwe", "larkin", "sungrow", "custom"]) {
  const d = data[name];
  const [file, back] = convert(d);
  assert.deepStrictEqual(back.pts, round(d.pts), name + " points differ");
  for (const k of ["name", "key", "slave", "baud", "fmt", "poll", "retry"]) assert.strictEqual(back[k], d[k], name + " " + k);
  assert.strictEqual(back.tpl, ("u:" + d.name.slice(0, 17)));
  assert(!/"ch"|board|mqtt|wifi/i.test(file));
  console.log(name, d.pts.length, "points,", file.length, "bytes");
  if (name === "goodwe") console.log(file.split("\n").filter((l, i) => i < 14 || l.includes("mppt1_p") || l.includes('"f"')).join("\n"));
}

// switched-off points, offsets, a duplicate key (source named by position), a bit
const odd = plain(data.custom);
odd.pts = [
  [1, 1, "a", "A", "V", 3, 1, 1, 0, 0.5, -3.25, 2, 0, 0, 0, -1, -1, -1],
  [0, 0, "a", "Old A", "", 4, 2, 1, 22, 1, 0, 0, 0, 0, 15, -1, -1, -1],
  [1, 1, "s", "Sum", "V", 0, 0, 0, 0, 1, 0, 1, 4, 0, 0, 1, 0, -1],
];
const [oddFile, oddBack] = convert(odd);
assert.deepStrictEqual(oddBack.pts, odd.pts);
assert(oddFile.includes('"sources":[2,1]') && oddFile.includes('"use":false') && oddFile.includes('"publish":false'));

// a hand-written file with only the needed fields
const small = { type: "ress-modbus-template", version: 1, name: "My meter", key: "my_meter", slave_id: 3, baud: 19200, serial: "8E1", poll_ms: 2000, retry_ms: 9000,
  points: [{ key: "v", function: 3, address: 10, registers: 2, type: "Float ABCD" }] };
assert.deepStrictEqual(plain(ctx.fromTemplate(small)).pts, [[1, 1, "v", "", "", 3, 10, 2, 6, 1, 0, 0, 0, 0, 0, -1, -1, -1]]);

// wrong files are refused with a reason
const bad = (change, words) => {
  const t = plain(small);
  change(t);
  assert.throws(() => ctx.fromTemplate(t), (e) => e.message.includes(words), words);
};
bad((t) => { t.type = "x"; }, "not a RESS template");
bad((t) => { t.version = 2; }, "newer version");
bad((t) => { t.name = ""; }, '"name"');
bad((t) => { t.key = "Bad Key"; }, '"key"');
bad((t) => { t.slave_id = 248; }, "slave_id");
bad((t) => { t.baud = 1000; }, "baud");
bad((t) => { t.serial = "7E1"; }, "serial");
bad((t) => { t.poll_ms = 10; }, "poll_ms");
bad((t) => { t.points = []; }, "1 to 64");
bad((t) => { t.points = Array(65).fill(t.points[0]); }, "1 to 64");
bad((t) => { t.points = [null]; }, "Point 1");
bad((t) => { t.points[0].type = "int16"; }, 'unknown "type"');
bad((t) => { t.points[0].calc = "x"; }, 'unknown "calc"');
bad((t) => { t.points[0].address = "10"; }, "address");
bad((t) => { t.points[0].sources = ["zz"]; }, "unknown source");
bad((t) => { t.points[0].sources = [5]; }, "unknown source");
assert.throws(() => ctx.fromTemplate(null));
console.log("conversion checks ok");
