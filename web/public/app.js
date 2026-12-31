const $ = id => document.getElementById(id);
const form = $("form"), host = $("host"), code = $("code"), go = $("go"), note = $("note"), live = $("live"), preview = $("preview");
let worker, stream;

const store = {
  get() { try { return JSON.parse(localStorage.getItem("dualview") || "{}"); } catch { return {}; } },
  set(v) { try { localStorage.setItem("dualview", JSON.stringify(v)); } catch {} },
};
const saved = store.get();
saved.id ||= Array.from(crypto.getRandomValues(new Uint8Array(16)));
saved.viewers ||= {};
store.set(saved);

const mobile = /iPhone|iPad|iPod|Android/.test(navigator.userAgent) || (navigator.platform === "MacIntel" && navigator.maxTouchPoints > 1);
const able = !!navigator.mediaDevices?.getDisplayMedia && "MediaStreamTrackProcessor" in window;
if (mobile || !able) {
  $("cannot").hidden = false;
  $("cannot-why").textContent = mobile
    ? "Phones and tablets, including the iPad, don't let websites see the screen. Open this page on a computer in Chrome or Edge."
    : "This browser can't send your screen to a 3DS. Open this page in Chrome or Edge on a computer.";
  form.hidden = true;
}

const local = t => {
  const p = t.split(".").map(Number);
  return /^\d{1,3}(\.\d{1,3}){3}$/.test(t) && p.every(n => n < 256) && (p[0] === 10 || (p[0] === 172 && p[1] > 15 && p[1] < 32) || (p[0] === 192 && p[1] === 168) || (p[0] === 169 && p[1] === 254));
};
const known = () => saved.viewers[host.value.trim()];
function refresh() {
  $("code-row").hidden = !!known();
  $("known").hidden = !known();
}
host.value = saved.last || "";
host.addEventListener("input", refresh);
$("forget").addEventListener("click", () => { delete saved.viewers[host.value.trim()]; store.set(saved); refresh(); code.focus(); });
refresh();

function tell(text, bad) { note.textContent = text; note.classList.toggle("bad", !!bad); }

form.addEventListener("submit", async e => {
  e.preventDefault();
  const address = host.value.trim(), digits = code.value.replace(/\D/g, "");
  if (!local(address)) { tell("Check the address. It looks like 192.168.1.19 and is on the 3DS's bottom screen.", true); host.focus(); return; }
  if (!known() && digits.length !== 6) { tell("Type the 6-digit code from the 3DS's bottom screen.", true); code.focus(); return; }
  tell("Pick the game window or screen to show.");
  go.disabled = true;
  try {
    stream = await navigator.mediaDevices.getDisplayMedia({ video: { frameRate: { ideal: 30, max: 30 } }, audio: false });
  } catch { tell("Nothing was shared. Choose a window or screen to continue."); go.disabled = false; return; }
  tell("Looking for the 3DS. If the browser asks to connect to devices on your network, choose Allow.");
  try { // on the page itself, so the permission question has somewhere to appear
    const r = await fetch(`http://${address}:5051/`, { targetAddressSpace: "local", cache: "no-store" });
    if ((await r.json()).app !== "DualView") throw 0;
  } catch {
    let denied = false;
    for (const name of ["local-network", "local-network-access"]) try { denied ||= (await navigator.permissions.query({ name })).state === "denied"; } catch {}
    finish(denied ? "The browser is blocking access to your network. Click the icon beside the web address, allow local network access, and try again."
      : "The 3DS didn't answer. Check that DualView 1.2.0 or newer is open on it, that the address matches, and that both are on the same Wi-Fi.", true);
    return;
  }
  saved.last = address; store.set(saved);
  const track = stream.getVideoTracks()[0];
  track.contentHint = "motion";
  preview.srcObject = stream;
  begin(address, digits, false);
  form.hidden = true; live.hidden = false;
  show("Connecting", "");
});

let heard = 0, approved = false, restarts = 0;
function begin(address, digits, resume) {
  // a clone each time, so a stuck worker cannot hold on to the picture source
  const track = stream.getVideoTracks()[0].clone(), { readable } = new MediaStreamTrackProcessor({ track });
  const mine = worker = new Worker("worker.js"), calls = new Map();
  mine.release = () => { mine.terminate(); track.stop(); calls.forEach(c => c.abort()); };
  heard = performance.now();
  mine.onmessage = async ({ data }) => {
    if (mine !== worker) return;
    heard = performance.now();
    if (data.cancel) { calls.get(data.cancel)?.abort(); return; }
    if (!data.request) { update(data, address); return; }
    let answer = null;
    const call = new AbortController();
    calls.set(data.request, call);
    try {
      const r = await fetch(data.url, { method: "POST", body: data.body, headers: { "Content-Type": "text/plain" }, targetAddressSpace: "local", cache: "no-store", signal: call.signal });
      if (r.ok) answer = await r.arrayBuffer();
    } catch {}
    calls.delete(data.request);
    if (mine === worker) mine.postMessage({ answer: data.request, data: answer }, answer ? [answer] : []);
  };
  mine.onerror = () => { if (mine === worker) finish("Something went wrong on this page. Reload it and try again.", true); };
  const key = saved.viewers[address];
  mine.postMessage({ host: address, id: new Uint8Array(saved.id), key: key && new Uint8Array(key), code: digits, readable, resume }, [readable]);
  mine.address = address;
}
// The worker reports at least once a second. If it goes quiet it is stuck, so start another.
setInterval(() => {
  if (!worker || !approved || performance.now() - heard < 3500) return;
  console.warn("DualView worker stopped answering, restarting it");
  const { address } = worker;
  worker.release();
  if (++restarts > 20) { finish("The browser keeps stopping the picture. Close other tabs, or share the whole screen instead of one window.", true); return; }
  show("Reconnecting", "The browser stopped sending pictures. Starting again.");
  begin(address, "", true);
}, 1000);

function show(title, detail) { $("state").textContent = title; if (detail !== undefined) $("detail").textContent = detail; }
function update(m, address) {
  switch (m.state) {
    case "approval": show("Press A on the 3DS", "It's asking whether to show this computer."); break;
    case "paired": saved.viewers[address] = Array.from(m.key); store.set(saved); break;
    case "streaming": approved = true; show("Showing on your 3DS", ""); break;
    case "paused": show("Frozen on the 3DS", "Press X on the 3DS to continue."); break;
    case "reconnecting": show("Reconnecting", "The Wi-Fi connection dropped. Trying for up to 30 seconds."); break;
    case "stats": if ($("state").textContent === "Showing on your 3DS") show("Showing on your 3DS", `${Math.round(m.fps)} pictures a second, ${m.delay} ms delay`); break;
    case "ended":
      if (m.code === 7) { delete saved.viewers[address]; store.set(saved); } // the 3DS forgot us
      if (m.code === 7) finish("This 3DS doesn't remember this computer. Type the code from its bottom screen.", true);
      else finish(m.code === 14 ? "Sharing stopped." : `${m.text} ${m.code === 13 ? "Check that both are on the same Wi-Fi." : m.fix}${m.left > 0 ? ` Tries left: ${m.left}.` : ""}`, m.code !== 14);
  }
}
function finish(text, bad) {
  worker?.release(); worker = null; approved = false; restarts = 0;
  stream?.getTracks().forEach(t => t.stop()); stream = null;
  preview.srcObject = null;
  live.hidden = true; form.hidden = false; go.disabled = false;
  code.value = "";
  refresh(); tell(text, bad);
}
addEventListener("pagehide", () => worker?.release());
$("stop").addEventListener("click", () => { worker?.postMessage({ stop: true }); setTimeout(() => worker && finish("Sharing stopped."), 1500); });
