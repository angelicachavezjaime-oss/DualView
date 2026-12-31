// Runs apart from the page so sharing carries on while the game has the screen.
const HELLO = 1, AUTH = 2, AUTH_RESULT = 3, CONFIG = 4, FRAME = 5, ACK = 6, VIEW = 7, PAUSE = 8, PING = 9, BYE = 10;
const PENDING = 1, APPROVED = 2, WRONG = 4, NOT_PAIRED = 7, BUSY = 8, PROTOCOL = 11, LOST = 12, UNREACHABLE = 13, USER_STOPPED = 14, INTERNAL = 16;
const QUALITY = [35, 50, 70];
const sleep = ms => new Promise(r => setTimeout(r, ms));
const now = () => Math.round(performance.now()) >>> 0;
class Ended extends Error { constructor(code, left = -1) { super("ended"); this.code = code; this.left = left; } }

let wasm, stopping = false, wake = () => {};
let latest = null, fresh = false;           // newest picture from the browser
const say = (state, extra = {}) => postMessage({ state, ...extra });
const mem = (ptr, len) => new Uint8Array(wasm.memory.buffer, ptr, len);
const cstr = ptr => { const m = new Uint8Array(wasm.memory.buffer); let e = ptr; while (m[e]) e++; return new TextDecoder().decode(m.slice(ptr, e)); };

async function load() {
  const env = { random: (p, n) => { const b = crypto.getRandomValues(new Uint8Array(n)); mem(p, n).set(b); } };
  const { instance } = await WebAssembly.instantiateStreaming(fetch("dualview.wasm"), { env });
  wasm = instance.exports;
}

// Chrome only lets the page itself reach http:// devices on the local network, so
// it makes each request for us. Timers stay here, where hidden tabs don't slow them.
let calls = 0;
const waiting = new Map();
function request(url, body) {
  return new Promise(resolve => {
    const id = ++calls, done = data => { clearTimeout(timer); waiting.delete(id); resolve(data); };
    const timer = setTimeout(() => { postMessage({ cancel: id }); done(null); }, 4000);
    waiting.set(id, done);
    postMessage({ request: id, url, body }, [body]);
  });
}

class Link {
  constructor(host) {
    const id = Array.from(crypto.getRandomValues(new Uint8Array(8)), b => b.toString(16).padStart(2, "0")).join("");
    this.url = `http://${host}:5051/t/${id}`;
    this.out = []; this.in = new Uint8Array(0); this.inbox = []; this.closed = false; this.sent = 0;
    wasm.reset();
  }
  queue(type, payload = new Uint8Array(0), flags = 0, ts = now()) {
    mem(wasm.io() + 20, payload.length).set(payload);
    const n = wasm.seal(type, flags, ts, payload.length);
    if (!n) throw new Ended(INTERNAL);
    this.out.push(mem(wasm.io(), n).slice());
  }
  // One round trip: everything queued goes out, everything the 3DS has to say comes back.
  async exchange() {
    const body = new Blob(this.out);
    this.out = []; this.sent += body.size;
    const data = await request(this.url, await body.arrayBuffer());
    if (!data) throw new Ended(LOST);
    if (data[0] === 2) throw new Ended(BUSY);
    const all = new Uint8Array(this.in.length + data.length - 1);
    all.set(this.in); all.set(data.subarray(1), this.in.length);
    this.in = all;
    if (data[0] === 1) this.closed = true;
  }
  // Opened one at a time, because the first encrypted message can arrive with the plain one before it.
  next() {
    if (this.in.length < 20) { if (this.closed) throw new Ended(LOST); return null; }
    mem(wasm.io(), 20).set(this.in.subarray(0, 20));
    const len = wasm.peek();
    if (len < 0) throw new Ended(-len);
    if (this.in.length < 20 + len) { if (this.closed) throw new Ended(LOST); return null; }
    mem(wasm.io(), 20 + len).set(this.in.subarray(0, 20 + len));
    const type = this.in[5], flags = this.in[6];
    this.in = this.in.slice(20 + len);
    const n = wasm.open();
    if (n < 0) throw new Ended(PROTOCOL);
    const p = mem(wasm.io() + 20, n).slice();
    if (type === BYE) throw new Ended(p[0] || LOST);
    return { type, flags, p, v: new DataView(p.buffer) };
  }
  async wait(type, ms) {
    let ping = performance.now();
    for (const end = performance.now() + ms; performance.now() < end;) {
      await this.exchange();
      for (let m; (m = this.next());) {
        if (m.type === type) return m;
        if (m.type !== PING) throw new Ended(PROTOCOL);
      }
      if (stopping) throw new Ended(USER_STOPPED);
      if (type === AUTH_RESULT && ms > 20000 && performance.now() - ping > 900) { ping = performance.now(); this.queue(PING, new Uint8Array(4)); }
      await sleep(80);
    }
    throw new Ended(LOST);
  }
}

async function handshake(link, who, resume) {
  const paired = !!who.key, secret = paired ? who.key : new TextEncoder().encode(who.code);
  mem(wasm.arg(), secret.length).set(secret);
  wasm.kx_start(paired ? 1 : 0, secret.length);
  const hello = new Uint8Array(100);
  hello[0] = paired ? 1 : 0; hello[2] = resume ? 1 : 0;
  hello.set(who.id, 4);
  hello.set(new TextEncoder().encode("Computer").subarray(0, 31), 20);
  hello.set(mem(wasm.arg(), 32), 52);
  hello.set(crypto.getRandomValues(new Uint8Array(16)), 84);
  link.queue(HELLO, hello);
  let m = await link.wait(HELLO, 10000);
  if (m.p.length !== 84) throw new Ended(PROTOCOL);
  if (m.p[0]) throw new Ended(m.p[0]);
  mem(wasm.arg(), 184).set(new Uint8Array([...hello, ...m.p]));
  if (!wasm.kx_finish()) throw new Ended(PROTOCOL);
  link.queue(AUTH, mem(wasm.arg(), 32).slice());
  m = await link.wait(AUTH_RESULT, 10000);
  if (m.p[0] !== PENDING) throw new Ended(m.p[0], m.p[1]);
  mem(wasm.arg(), 32).set(m.p.subarray(4, 36));
  if (!wasm.check()) throw new Ended(PROTOCOL);
  if (!resume) say("approval");
  m = await link.wait(AUTH_RESULT, 70000);
  if (m.p[0] !== APPROVED) throw new Ended(m.p[0]);
  who.key = m.p.slice(4, 36);
  say("paired", { key: who.key });
}

// The graphics chip can stop answering, for example while a game has it. Give a
// picture two seconds, then switch to a canvas that lives in ordinary memory.
let canvas, ctx, plain = false;
function newCanvas() {
  canvas = new OffscreenCanvas(16, 16);
  ctx = canvas.getContext("2d", { alpha: false, willReadFrequently: plain });
}
async function picture(crop, quality) {
  if (!canvas) newCanvas();
  const [x, y, w, h, ow, oh] = crop;
  if (canvas.width !== ow || canvas.height !== oh) { canvas.width = ow; canvas.height = oh; }
  ctx.imageSmoothingQuality = "medium";
  ctx.drawImage(latest, x, y, w, h, 0, 0, ow, oh);
  let timer;
  const late = new Promise((_, no) => (timer = setTimeout(() => no(new Error("picture took too long")), 2000)));
  try {
    const blob = await Promise.race([canvas.convertToBlob({ type: "image/jpeg", quality: quality / 100 }), late]);
    return new Uint8Array(await Promise.race([blob.arrayBuffer(), late]));
  } finally { clearTimeout(timer); late.catch(() => {}); }
}
function cropFor(view, w, h, overview) {
  wasm.view(view.mode, view.zoom, view.cx, view.cy, w, h, overview ? 1 : 0);
  return Array.from(new Uint16Array(wasm.memory.buffer.slice(wasm.arg(), wasm.arg() + 12)));
}

async function stream(link) {
  let view = { mode: 0, preset: 1, zoom: 256, cx: 32768, cy: 32768 }, dirty = true, paused = false;
  let id = 0, quality = 50, avg = 0, since = 0, delay = 0, rtt = 0, lastPing = 0, lastMap = 0, acked = 0;
  let tick = performance.now(), sentAt = 0;
  const flying = new Map();
  let ready = [], making = false, broken = null, failures = 0;
  const build = async overview => {
    const w = latest.displayWidth, h = latest.displayHeight, mode = view.mode, crop = cropFor(view, w, h, overview), began = now();
    const jpeg = await picture(crop, overview ? 40 : quality), msg = new Uint8Array(28 + jpeg.length), v = new DataView(msg.buffer);
    if (msg.length + 16 > 160 * 1024) { quality = Math.max(20, quality - 15); dirty = true; return false; }
    const n = ++id;
    v.setUint32(0, n, true);
    [w, h, ...crop].forEach((x, i) => v.setUint16(4 + i * 2, x, true));
    msg[20] = mode; msg[21] = overview ? 1 : 0; msg[22] = overview ? 40 : quality; msg[23] = 30;
    v.setUint16(24, Math.min(65535, delay), true);
    msg.set(jpeg, 28);
    ready.push({ msg, began, n });
    return crop[2] < w || crop[3] < h;
  };
  const make = async t => {
    const cropped = await build(false);
    if (cropped && flying.size < 1 && t - lastMap > 2000) { lastMap = t; await build(true); }
  };
  say("streaming");
  for (;;) {
    let busy = false;
    if (broken) throw broken;
    if (stopping) { link.queue(BYE, new Uint8Array([USER_STOPPED])); await link.exchange().catch(() => {}); throw new Ended(USER_STOPPED); }
    const t = performance.now();
    if (t - lastPing > 1000) { lastPing = t; const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, now(), true); link.queue(PING, b); }
    if (ready.length) {
      for (const { msg, began, n } of ready) { link.queue(FRAME, msg, 0, began); flying.set(n, began); }
      ready = []; busy = true;
    }
    for (const [n, began] of flying) if (((now() - began) >>> 0) > 3000) flying.delete(n); // never answered
    if (latest && !paused && !making && flying.size < 2 && (fresh || dirty) && t - sentAt >= 30) {
      fresh = dirty = false; sentAt = t; making = true;
      make(t).then(() => { failures = 0; }, e => {
        if (e instanceof Ended) { broken = e; return; }
        console.warn("DualView picture problem:", e);
        plain = true; canvas = null; dirty = true;
        if (++failures > 5) broken = new Ended(INTERNAL);
      }).finally(() => { making = false; wake(); });
    }
    const before = performance.now();
    await link.exchange();
    if (!busy) rtt = rtt ? rtt * .8 + (performance.now() - before) * .2 : performance.now() - before;
    for (let m; (m = link.next());) {
      if (m.type === ACK && m.p.length === 12) {
        const n = m.v.getUint32(0, true);
        if (!flying.has(n)) continue;
        const ms = (now() - flying.get(n)) >>> 0;
        flying.delete(n); acked++; since++;
        delay = Math.max(0, Math.round(ms - rtt / 2));
        avg = avg ? avg * .8 + ms * .2 : ms;
        const top = QUALITY[view.preset];
        if (avg > 150 && since >= 6 && quality > top - 20) { quality = Math.max(top - 20, quality - 5); since = 0; }
        else if (avg < 100 && since >= 15 && quality < top) { quality = Math.min(top, quality + 3); since = 0; }
      } else if (m.type === VIEW && m.p.length === 8) {
        if (m.p[1] !== view.preset) quality = QUALITY[m.p[1]] ?? 50;
        view = { mode: m.p[0], preset: m.p[1], zoom: m.v.getUint16(2, true), cx: m.v.getUint16(4, true), cy: m.v.getUint16(6, true) };
        dirty = true;
      } else if (m.type === PAUSE) {
        paused = m.p[0] !== 0; dirty = true;
        say(paused ? "paused" : "streaming");
      } else if (m.type === PING && !(m.flags & 2)) link.queue(PING, m.p, 2);
    }
    if (performance.now() - tick >= 1000) {
      const s = (performance.now() - tick) / 1000;
      say("stats", { fps: acked / s, delay, quality, kbps: link.sent / 1024 / s });
      acked = 0; link.sent = 0; tick = performance.now();
    }
    if (!busy && !link.out.length && !ready.length) await Promise.race([sleep(flying.size ? 8 : 60), new Promise(r => (wake = r))]);
  }
}

async function run(host, who, resume) {
  let lostAt = 0, busyTries = 5;
  for (;;) {
    try {
      const link = new Link(host);
      await handshake(link, who, resume);
      resume = true; lostAt = 0;
      await stream(link);
    } catch (e) {
      if (!(e instanceof Ended)) { console.error(e); e = new Ended(INTERNAL); }
      if (stopping) e = new Ended(USER_STOPPED);
      if (resume && (e.code === LOST || e.code === BUSY)) {
        lostAt ||= performance.now();
        if (performance.now() - lostAt < 30000) { say("reconnecting"); await sleep(500); continue; }
      } else if (!resume && e.code === BUSY && busyTries-- > 0) { await sleep(1200); continue; } // a page reload frees up in a few seconds
      if (!resume && e.code === LOST) e.code = UNREACHABLE;
      say("ended", { code: e.code, left: e.left, text: cstr(wasm.text(e.code)), fix: cstr(wasm.fix(e.code)) });
      return;
    }
  }
}

async function readFrames(readable) {
  const reader = readable.getReader();
  for (;;) {
    const { value, done } = await reader.read();
    if (done) { stopping = true; wake(); return; }
    latest?.close(); // keep exactly one, the newest
    latest = value; fresh = true; wake();
  }
}

onmessage = async ({ data }) => {
  if (data.answer) { waiting.get(data.answer)?.(data.data && new Uint8Array(data.data)); return; }
  if (data.stop) { stopping = true; wake(); return; }
  await load();
  readFrames(data.readable);
  run(data.host, { id: data.id, key: data.key, code: data.code }, !!data.resume);
};
