// Remove macOS support: review exactly what goes, confirm by typing REMOVE, then watch it happen.
// Every path and label is inserted with textContent, never as HTML.
"use strict";

const U = { opts: { remove_installer: true, remove_shared_folder: false }, token: "", appimage: "", pkg: "" };
const pane = document.getElementById("pane");

async function api(path, opts) {
  const r = await fetch(path, opts);
  let body = {};
  try { body = await r.json(); } catch { /* daemon gone or non-JSON */ }
  return { status: r.status, body };
}

function el(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined) e.textContent = text;
  return e;
}

function gb(bytes) {
  if (bytes >= 1e9) return (bytes / 1073741824).toFixed(1) + " GB";
  if (bytes >= 1e6) return Math.round(bytes / 1048576) + " MB";
  return bytes > 0 ? "under 1 MB" : "";
}

function goHome() { location.replace("/"); }

function show(...children) {
  pane.replaceChildren(...children);
  pane.scrollTop = 0;
}

// Rows with the same label (e.g. several cache folders) are shown once, with their sizes summed.
function groupItems(items) {
  const out = new Map();
  for (const it of items) {
    const key = it.label;
    const g = out.get(key) || { label: it.label, bytes: 0, paths: [] };
    g.bytes += it.bytes; g.paths.push(it.path);
    out.set(key, g);
  }
  return [...out.values()];
}

function section(title, items) {
  if (!items.length) return null;
  const wrap = el("section", "group");
  wrap.append(el("h3", "", title));
  const card = el("div", "group-card");
  for (const g of groupItems(items)) {
    const row = el("div", "row");
    const text = el("div");
    text.append(el("div", "row-title", g.label));
    const sub = el("div", "row-sub path-list");
    for (const p of g.paths) sub.append(el("div", "", p));
    text.append(sub);
    row.append(text, el("div", "row-size", gb(g.bytes)));
    card.append(row);
  }
  wrap.append(card);
  return wrap;
}

function option(id, label, checked, onChange) {
  const lab = el("label", "check");
  const box = el("input");
  box.type = "checkbox"; box.id = id; box.checked = checked;
  box.onchange = () => onChange(box.checked);
  lab.append(box, el("span", "", label));
  return lab;
}

async function review() {
  show(el("p", "lede", "Checking what WSML installed on this computer…"));
  const { status, body } = await api("/api/uninstall/plan", {
    method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(U.opts),
  });
  if (status !== 200 || !body.plan) {
    return show(el("h2", "", "Couldn't prepare the removal"),
                el("div", "err", body.error || "WSML's background service didn't answer."),
                footer(["Back", goHome]));
  }
  U.token = body.token;
  U.appimage = body.appimage || "";  // shown on the final screen: the one file WSML can't delete itself
  U.pkg = body.package || "";        // set when a system package (e.g. the AUR's wsml-bin) installed WSML
  const plan = body.plan;
  const items = [];

  items.push(el("h2", "", "Remove macOS support?"));
  if (plan.error) {
    items.push(el("div", "err", plan.error), footer(["Back", goHome]));
    return show(...items);
  }
  items.push(el("p", "lede",
    `This deletes the macOS runtime and the Mac apps installed in it, and frees about ${gb(plan.total_bytes) || "a little space"}. ` +
    "It can't be undone. To use Mac apps again later, WSML sets macOS up from scratch."));
  if (body.setup_running) items.push(el("div", "note", "macOS setup is still running. It will be stopped first."));
  if (body.app_installing) items.push(el("div", "err", "A Mac app is being installed. Wait for it to finish before removing macOS support."));

  const sel = plan.items.filter((i) => i.selected);
  items.push(section("macOS runtime and data", sel.filter((i) => i.kind === "storage")));
  items.push(section("Desktop integration", sel.filter((i) => i.kind === "desktop" || i.kind === "mime-defaults")));
  items.push(section("Settings", sel.filter((i) => i.kind === "config")));

  const opts = el("section", "group");
  const installer = plan.items.find((i) => i.optional && i.path.endsWith("/installers"));
  const shared = plan.items.find((i) => i.optional && i.path.endsWith("/fs"));
  if (installer || shared) opts.append(el("h3", "", "Options"));
  if (installer) opts.append(option("opt-installer", `Also delete the downloaded macOS installer (${gb(installer.bytes)}). Keeping it makes a later reinstall skip the download.`,
                                    U.opts.remove_installer, (v) => { U.opts.remove_installer = v; review(); }));
  if (shared) opts.append(option("opt-shared", `Also delete the shared folder and the files you put in it (${gb(shared.bytes)}): ${shared.path}`,
                                 U.opts.remove_shared_folder, (v) => { U.opts.remove_shared_folder = v; review(); }));
  if (opts.childElementCount) items.push(opts);

  const kept = [...plan.kept, ...plan.items.filter((i) => !i.selected).map((i) => `${i.path} (kept: your choice)`)];
  if (kept.length) {
    const d = el("details", "kept");
    d.append(el("summary", "", `Left in place (${kept.length})`));
    const ul = el("ul");
    for (const k of kept) ul.append(el("li", "", k));
    d.append(ul);
    items.push(d);
  }

  const confirm = el("div", "confirm");
  const lab = el("label", "", "Type REMOVE to confirm");
  const input = el("input");
  input.id = "confirm-word"; input.autocomplete = "off"; input.spellcheck = false;
  lab.htmlFor = input.id;
  confirm.append(lab, input);
  items.push(confirm);

  const go = el("button", "btn danger", "Remove macOS support");
  go.disabled = true;
  input.oninput = () => { go.disabled = input.value !== "REMOVE" || !!body.app_installing; };
  go.onclick = () => begin(input.value);
  const cancel = el("button", "btn quiet", "Cancel");
  cancel.onclick = goHome;
  const f = el("div", "foot"); f.append(go, cancel);
  items.push(f);

  show(...items.filter(Boolean));
}

function footer(...buttons) {
  const f = el("div", "foot");
  for (const [label, fn, primary] of buttons) {
    const b = el("button", primary ? "btn primary" : "btn", label);
    b.onclick = fn; f.append(b);
  }
  return f;
}

async function begin(word) {
  const { status, body } = await api("/api/uninstall/begin", {
    method: "POST", headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ token: U.token, confirm: word }),
  });
  if (status !== 200) {
    await review();
    pane.insertBefore(el("div", "err", body.error || "Removal didn't start."), pane.children[1] || null);
    return;
  }
  progress();
}

function progress() {
  const step = el("p", "lede", "Stopping macOS…");
  show(el("h2", "", "Removing macOS support"), el("div", "busy-line"), step);
  const tick = async () => {
    let s;
    try { s = (await api("/api/uninstall/status")).body; } catch { s = null; }
    if (!s || !s.state) { setTimeout(tick, 1000); return; }
    if (s.state === "stopping" || s.state === "removing") {
      step.textContent = s.step ? s.step + "…" : "Working…";
      setTimeout(tick, 500);
      return;
    }
    finished(s);
  };
  tick();
}

function finished(s) {
  const r = s.result || { removed: [], failed: [], kept: [], freed_bytes: 0 };
  const items = [];
  if (s.state === "done") {
    items.push(el("h2", "", "macOS support was removed"));
    items.push(el("p", "lede", `Freed ${gb(r.freed_bytes) || "some space"}. WSML's background service has stopped.`));
  } else if (!s.removed_anything) {
    items.push(el("h2", "", "Nothing was removed"));
    items.push(el("div", "err", s.error || "Removal stopped before it started."));
    items.push(footer(["Try again", () => review(), true], ["Back", goHome]));
    return show(...items);
  } else {
    items.push(el("h2", "", "Removal finished with problems"));
    items.push(el("div", "err", s.error || "Some items couldn't be removed."));
    const ul = el("ul", "failed");
    for (const f of r.failed) ul.append(el("li", "", f));
    items.push(ul);
  }
  let where = "The WSML program itself is still on this computer. Opening it again starts a fresh setup.";
  if (U.pkg) where = `The WSML program itself is still installed. Remove it with: sudo pacman -R ${U.pkg}. Opening it again starts a fresh setup.`;
  else if (U.appimage) where = `The WSML app itself is still at ${U.appimage}. Delete that file to remove it completely. Opening it again starts a fresh setup.`;
  items.push(el("p", "lede", where));
  const close = el("button", "btn primary", "Close");
  close.onclick = () => {
    window.close();
    // Browsers ignore close() after in-page navigation; say so instead of doing nothing.
    setTimeout(() => { close.replaceWith(el("p", "lede", "You can close this window now.")); }, 400);
  };
  const f = el("div", "foot"); f.append(close);
  items.push(f);
  show(...items);
}

(async () => {
  const { body } = await api("/api/uninstall/status");
  if (body && (body.state === "stopping" || body.state === "removing")) return progress();
  if (body && (body.state === "done" || (body.state === "failed" && body.removed_anything))) return finished(body);
  review();
})();
