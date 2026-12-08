#!/usr/bin/env node
// Two-peer network test. Launches two isolated instances of the standalone
// dev host (A and B), drives both through the QML inspector (logos-qt-mcp,
// newline-delimited JSON over TCP) and checks the network twin end to end on
// the live delivery fleet: the two pair through a pres1_ code, join the same
// room on logos.dev, publish beacons, and each recognises the other's
// pairwise tag in a beacon that arrived over the network.
//
//   PRESENCE_RUN=./result-ui-dev/bin/run-logos-standalone-ui \
//   PRESENCE_MODULES=/path/to/modules  PRESENCE_WORK=/path/to/workdir \
//   node tests/two-peer.mjs
//
// delivery_module is an optional dependency, so the ui-dev host does not
// bundle it. PRESENCE_MODULES must be a modules directory holding
// capability_module, modules_state, delivery_module (0.4.0 or later) and the
// modules delivery 0.4 requires: rln_module, rln_lez_module and
// membership_allocation_client_module. rln_lez_module does not build from
// source on every Mac, so the portable (Basecamp) packages of these modules
// can be used; they link QtRemoteObjects from the app bundle, which the dev
// host does not ship, so then also set DYLD_FALLBACK_FRAMEWORK_PATH to the
// lib dir of a qtremoteobjects 6.9.2 store path.
//
// Each instance gets its own HOME, user dir and data dir: CFFIXED_USER_HOME
// moves QStandardPaths (the contact list and seed) into that HOME, and
// PRESENCE_SETTINGS_INI points the settings at a file there. On macOS neither
// follows HOME alone, and QSettings ignores CFFIXED_USER_HOME too, so both are
// needed or the instances read and write the user's own Presence data.
// Logs and screenshots land in PRESENCE_WORK.
//
// B also exercises the adopt path: it starts with the test-only hook
// PRESENCE_TEST_FOREIGN_NODE=logos.dev, so a node exists before Presence
// calls createNode, as if another app had created it. B must adopt it, read
// its network from the node record, and still pass every step.
//
// `node tests/two-peer.mjs --mismatch` runs one instance instead, whose
// foreign node is on logos.test, and checks that Presence names that network
// and says it expects logos.dev. It needs no second instance and no peers.

import net from "node:net";
import fs from "node:fs";
import path from "node:path";
import { spawn, execSync } from "node:child_process";

const RUN = process.env.PRESENCE_RUN;
const MODULES = process.env.PRESENCE_MODULES || "";
const WORK = process.env.PRESENCE_WORK || path.resolve("two-peer-work");
if (!RUN) { console.error("PRESENCE_RUN is required"); process.exit(2); }
fs.mkdirSync(WORK, { recursive: true });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const stamp = () => new Date().toISOString().slice(11, 19);
const log = (...a) => console.log(`[${stamp()}]`, ...a);

class Inspector {
  constructor(port) { this.port = port; this.sock = null; this.id = 0; this.pending = new Map(); this.buf = ""; }
  async connect(timeoutMs = 90000) {
    const start = Date.now();
    for (;;) {
      try {
        await new Promise((res, rej) => {
          const s = net.createConnection({ host: "127.0.0.1", port: this.port });
          s.once("connect", () => { this.sock = s; res(); });
          s.once("error", rej);
          s.on("data", (c) => { this.buf += c.toString("utf-8"); this._drain(); });
          s.on("close", () => { this.sock = null; for (const [, p] of this.pending) p.reject(new Error("closed")); this.pending.clear(); });
        });
        return;
      } catch (e) {
        if (Date.now() - start > timeoutMs) throw new Error(`inspector :${this.port} not reachable: ${e.message}`);
        await sleep(500);
      }
    }
  }
  _drain() {
    let i;
    while ((i = this.buf.indexOf("\n")) !== -1) {
      const line = this.buf.slice(0, i).trim(); this.buf = this.buf.slice(i + 1);
      if (!line) continue;
      try { const m = JSON.parse(line); const p = this.pending.get(String(m.id)); if (p) { clearTimeout(p.t); this.pending.delete(String(m.id)); p.resolve(m); } } catch {}
    }
  }
  send(command, params = {}) {
    if (!this.sock) return Promise.reject(new Error("not connected"));
    const id = ++this.id;
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => { this.pending.delete(String(id)); reject(new Error(`timeout ${command}`)); }, 20000);
      this.pending.set(String(id), { resolve, reject, t });
      this.sock.write(JSON.stringify({ id, command, params }) + "\n");
    });
  }
  close() { if (this.sock) this.sock.destroy(); }
}

class Peer {
  constructor(name, port, extraEnv = {}) {
    this.name = name; this.port = port; this.extraEnv = extraEnv;
    this.home = path.join(WORK, `home-${name}`);
    this.userDir = path.join(this.home, "basecamp");
    this.logPath = path.join(WORK, `${name}.log`);
    this.proc = null; this.insp = null;
    this.infos = [];  // every distinct networkInfo seen, in order
  }
  async start() {
    fs.mkdirSync(this.home, { recursive: true });
    const env = {
      ...process.env,
      HOME: this.home,
      CFFIXED_USER_HOME: this.home,
      PRESENCE_SETTINGS_INI: path.join(this.home, "presence_ui.ini"),
      PRESENCE_TEST_LOG: path.join(WORK, `${this.name}.presence.log`),
      LOGOS_USER_DIR: this.userDir,
      QML_INSPECTOR_PORT: String(this.port),
      QT_QPA_PLATFORM: process.env.PRESENCE_PLATFORM || "offscreen",
      LOGOS_QML_HOT_RELOAD: "0",
      ...this.extraEnv,
    };
    const args = ["--user-dir", this.userDir];
    if (MODULES) args.push("--modules-dir", MODULES, "--load", "delivery_module");
    const out = fs.openSync(this.logPath, "a");
    this.proc = spawn(RUN, args, { env, stdio: ["ignore", out, out], cwd: WORK, detached: true });
    this.proc.on("exit", (code, sig) => { log(`${this.name}: process exited code=${code} sig=${sig}`); this.proc = null; });
    this.insp = new Inspector(this.port);
    await this.insp.connect();
    await this.waitFor(async () => (await this.eval("ready")) === true, 60000, "backend ready");
    log(`${this.name}: up`);
  }
  _children() {
    try {
      const pattern = this.userDir.replace(/^(.)/, "[$1]");
      const out = execSync(`pgrep -f ${JSON.stringify(pattern)} || true`, { encoding: "utf-8" });
      return out.split("\n").map((x) => parseInt(x, 10)).filter((n) => Number.isFinite(n) && n !== process.pid);
    } catch { return []; }
  }
  async stop() {
    if (this.insp) { this.insp.close(); this.insp = null; }
    const p = this.proc;
    if (p && p.pid) {
      try { process.kill(-p.pid, "SIGTERM"); } catch { try { p.kill("SIGTERM"); } catch {} }
      await Promise.race([new Promise((r) => p.once("exit", r)), sleep(8000)]);
      try { process.kill(-p.pid, "SIGKILL"); } catch {}
    }
    for (let i = 0; i < 20; i++) {
      const kids = this._children();
      if (!kids.length) break;
      for (const pid of kids) { try { process.kill(pid, i < 5 ? "SIGTERM" : "SIGKILL"); } catch {} }
      await sleep(500);
    }
    log(`${this.name}: stopped`);
  }
  // Evaluate a JS expression in the QML root context (the root has `backend`).
  async eval(expression) {
    const r = await this.insp.send("evaluate", { expression });
    if (r.error) throw new Error(`${this.name}: evaluate ${expression}: ${r.error}`);
    return r.result;
  }
  async net() {
    const st = { state: await this.eval("backend.networkState"), info: await this.eval("backend.networkInfo") };
    if (st.info && this.infos[this.infos.length - 1] !== st.info) { this.infos.push(st.info); log(`${this.name}: info: ${st.info}`); }
    return st;
  }
  // Presence's own network setup lines (PRESENCE_TEST_LOG) plus the host log.
  logText() {
    const read = (f) => { try { return fs.readFileSync(f, "utf-8"); } catch { return ""; } };
    return read(path.join(WORK, `${this.name}.presence.log`)) + read(this.logPath);
  }
  async friends() { return JSON.parse((await this.eval("backend.friendsJson")) || "[]"); }
  async observations() { return JSON.parse((await this.eval("backend.observationsJson")) || "[]"); }
  async screenshot(label) {
    try {
      const r = await this.insp.send("screenshot", {});
      if (r.image) fs.writeFileSync(path.join(WORK, `${this.name}-${label}.png`), Buffer.from(r.image, "base64"));
    } catch (e) { log(`${this.name}: screenshot failed: ${e.message}`); }
  }
  async waitFor(fn, timeoutMs, desc) {
    const start = Date.now();
    let last = "";
    while (Date.now() - start < timeoutMs) {
      try { if (await fn()) return; } catch (e) { last = e.message; }
      await sleep(1000);
    }
    throw new Error(`${this.name}: timed out waiting for ${desc}${last ? ` (last: ${last})` : ""}`);
  }
}

const results = [];
async function step(name, fn) {
  log(`--- ${name}`);
  try { await fn(); results.push({ name, ok: true }); log(`PASS ${name}`); }
  catch (e) { results.push({ name, ok: false, error: e.message }); log(`FAIL ${name}: ${e.message}`); throw e; }
}

const MISMATCH = process.argv.includes("--mismatch");
const A = new Peer("A", 3791);
const B = new Peer("B", 3792, { PRESENCE_TEST_FOREIGN_NODE: "logos.dev" });
const C = new Peer("C", 3793, { PRESENCE_TEST_FOREIGN_NODE: "logos.test" });
const peers = MISMATCH ? [C] : [A, B];
const room = `t${Date.now().toString(36)}`;
const q = (s) => JSON.stringify(s);

// A friend entry counts when it is present now and the match came from a
// beacon received over the network (not the simulated radio).
const seesOverNetwork = async (p, name) =>
  (await p.friends()).some((f) => f.name === name && f.here && f.source === "network");

async function main() {
  await Promise.all([A.start(), B.start()]);

  await step("1 fresh install defaults to logos.dev", async () => {
    for (const p of [A, B]) {
      const preset = await p.eval("backend.preset");
      if (preset !== "logos.dev") throw new Error(`${p.name}: preset is ${preset}`);
    }
  });

  await step("2 pair A and B through a pres1_ code", async () => {
    await A.eval("backend.createPairingCode()");
    let code = "";
    await A.waitFor(async () => (code = String(await A.eval("backend.lastPairingCode"))).startsWith("pres1_"), 20000, "pairing code");
    await B.eval(`backend.addContact("Alice", ${q(code)})`);
    await A.eval(`backend.addContact("Bob", ${q(code)})`);  // renames A's pending entry
    await A.waitFor(async () => String(await A.eval("backend.contactsJson")).includes("\"Bob\""), 20000, "A has Bob");
    await B.waitFor(async () => String(await B.eval("backend.contactsJson")).includes("\"Alice\""), 20000, "B has Alice");
    // The contact list and settings must have landed inside each instance's HOME.
    const find = (dir, name) => {
      for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
        const p = path.join(dir, e.name);
        if (e.isFile() && e.name === name) return p;
        if (e.isDirectory()) { const r = find(p, name); if (r) return r; }
      }
      return null;
    };
    for (const p of [A, B]) {
      if (!find(p.home, "contacts.json")) throw new Error(`${p.name}: contacts were not written inside its HOME`);
    }
  });

  await step(`3 both join room ${room} on logos.dev and subscribe`, async () => {
    for (const p of [A, B]) {
      await p.eval(`backend.applyRoomCode(${q(room)})`);
      await p.eval(`backend.applyRadioMode("network")`);
    }
    await Promise.all([A, B].map((p) =>
      p.waitFor(async () => fs.existsSync(path.join(p.home, "presence_ui.ini")), 20000, "settings written inside its HOME")));
    await Promise.all([A, B].map((p) =>
      p.waitFor(async () => (await p.net()).state === "connected", 240000, "network connected")));
  });

  await step("3b A created its node, B adopted the one made before it", async () => {
    const a = A.logText(), b = B.logText();
    if (!a.includes("presence_ui: created the delivery node on logos.dev")) throw new Error("A: no 'created the delivery node' log line");
    if (!b.includes("presence_ui: test hook createNode: ok")) throw new Error("B: the test hook did not create a node first");
    if (!b.includes("presence_ui: adopting the existing delivery node (created by another module)")) throw new Error("B: did not adopt");
    if (!b.includes("presence_ui: adopted node is on cluster 3 (logos.dev)")) throw new Error("B: did not read cluster 3 from the node record");
    if (!b.includes("presence_ui: subscribed to room " + room + "; anonymity level set by the module that created the node"))
      throw new Error("B: subscribe does not say the level was set by the module that created the node");
    if (!a.includes("presence_ui: subscribed to room " + room + "; anonymity level Preferred")) throw new Error("A: no subscribe line with its own level");
    if (B.infos.join(" | ").includes("Another app started")) throw new Error("B: warned about a network mismatch on the same network");
  });

  await step("4 each node reports its own beacon published", async () => {
    await Promise.all([A, B].map((p) =>
      p.waitFor(async () => (await p.net()).info.startsWith("Beacon published"), 240000, "a messagePropagated/messageSent event")));
  });

  await step("5 each recognises the other over the network", async () => {
    await Promise.all([
      A.waitFor(async () => { await A.net(); return seesOverNetwork(A, "Bob"); }, 300000, "Bob seen via network on A"),
      B.waitFor(async () => { await B.net(); return seesOverNetwork(B, "Alice"); }, 300000, "Alice seen via network on B"),
    ]);
    for (const p of [A, B]) {
      const obs = await p.observations();
      log(`${p.name}: friends ${JSON.stringify(await p.friends())}`);
      log(`${p.name}: ${obs.filter((o) => o.src === "network").length} network observations in the visible log, headcount ${await p.eval("backend.headcount")}`);
      const early = (p.logText().match(/arrived before the send reply/g) || []).length;
      log(`${p.name}: ${early} send(s) whose events came before the send reply`);
    }
  });
}

async function mismatch() {
  await C.start();
  await step("M1 adopting a logos.test node names that network", async () => {
    await C.eval(`backend.applyRoomCode(${q(room)})`);
    await C.eval(`backend.applyRadioMode("network")`);
    await C.waitFor(async () => {
      const st = await C.net();
      return st.state !== "starting" && st.state !== "offline";
    }, 240000, "connected or error");
    const b = C.logText();
    if (!b.includes("presence_ui: adopting the existing delivery node (created by another module)")) throw new Error("C: did not adopt");
    if (!b.includes("presence_ui: adopted node is on cluster 2 (logos.test); Presence expects logos.dev")) throw new Error("C: no cluster 2 log line");
    const want = "Another app started the delivery node on logos.test. Presence expects logos.dev";
    const st = await C.net();
    log(`C: final state ${st.state}: ${st.info}`);
    if (!st.info.includes(want)) throw new Error(`C: the network line does not name the mismatch: ${st.info}`);
  });
}

let failed = false;
try { await (MISMATCH ? mismatch() : main()); }
catch (e) {
  failed = true;
  log(`stopped: ${e.message}`);
  for (const p of peers) {
    if (p.insp) { try { log(`${p.name}: ${JSON.stringify(await p.net())} friends=${JSON.stringify(await p.friends())}`); } catch {} }
  }
}
for (const p of peers) { if (p.insp) await p.screenshot(failed ? "fail" : "end"); }
for (const p of peers) await p.stop();
log("=== results");
for (const r of results) log(`${r.ok ? "PASS" : "FAIL"} ${r.name}${r.error ? `: ${r.error}` : ""}`);
log(failed ? "FAILED" : `ALL ${results.length} STEPS PASS`);
process.exit(failed ? 1 : 0);
