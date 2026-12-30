/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mods.js — WebAssembly Mod Manager (100% compatible with Windows/Linux mod.ini & VFS)
 *
 * Supports importing any standard Hitman 2 Recomp mod folder (with mod.ini, locales/*.json,
 * asset overrides, and optional Mod SDK v2.0 .wasm side-module plugins), persisting them in
 * IndexedDB, toggling/reordering priority, and mounting them into /hm2/mods/<id>/ on launch.
 */
(function () {
  "use strict";

  const MODS_DB_NAME = "hm2_mods_cache_v1";
  const MODS_STORE   = "mods";
  const MODS_META_KEY = "hm2_mods_meta_v1";

  let modList = []; /* [{ id, name, author, version, description, plugin, hasWasm, enabled, fileCount }] */

  function openModsDB() {
    return new Promise((resolve) => {
      if (!window.indexedDB) { resolve(null); return; }
      try {
        const req = indexedDB.open(MODS_DB_NAME, 1);
        req.onupgradeneeded = () => {
          const db = req.result;
          if (!db.objectStoreNames.contains(MODS_STORE)) {
            db.createObjectStore(MODS_STORE);
          }
        };
        req.onsuccess = () => resolve(req.result);
        req.onerror   = () => resolve(null);
      } catch (_) { resolve(null); }
    });
  }

  function idbPut(db, key, val) {
    return new Promise((resolve) => {
      try {
        const tx = db.transaction(MODS_STORE, "readwrite");
        tx.objectStore(MODS_STORE).put(val, key);
        tx.oncomplete = () => resolve(true);
        tx.onerror    = () => resolve(false);
      } catch (_) { resolve(false); }
    });
  }

  function idbGet(db, key) {
    return new Promise((resolve) => {
      try {
        const tx = db.transaction(MODS_STORE, "readonly");
        const req = tx.objectStore(MODS_STORE).get(key);
        req.onsuccess = () => resolve(req.result);
        req.onerror   = () => resolve(null);
      } catch (_) { resolve(null); }
    });
  }

  function idbDelete(db, key) {
    return new Promise((resolve) => {
      try {
        const tx = db.transaction(MODS_STORE, "readwrite");
        tx.objectStore(MODS_STORE).delete(key);
        tx.oncomplete = () => resolve(true);
        tx.onerror    = () => resolve(false);
      } catch (_) { resolve(false); }
    });
  }

  function loadMeta() {
    try {
      const raw = localStorage.getItem(MODS_META_KEY);
      if (raw) {
        const parsed = JSON.parse(raw);
        if (Array.isArray(parsed)) modList = parsed;
      }
    } catch (_) {}
  }

  function saveMeta() {
    try { localStorage.setItem(MODS_META_KEY, JSON.stringify(modList)); } catch (_) {}
    updateBadge();
  }

  function parseModIni(text, fallbackId) {
    const meta = {
      id: fallbackId,
      name: fallbackId,
      author: "Desconhecido",
      version: "1.0",
      description: "",
      plugin: ""
    };
    if (!text) return meta;
    const lines = text.split(/\r?\n/);
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i].trim();
      if (!line || line.startsWith("#") || line.startsWith(";") || line.startsWith("[")) continue;
      const eq = line.indexOf("=");
      if (eq <= 0) continue;
      const k = line.slice(0, eq).trim().toLowerCase();
      const v = line.slice(eq + 1).trim();
      if (k === "name") meta.name = v;
      else if (k === "author") meta.author = v;
      else if (k === "version") meta.version = v;
      else if (k === "description") meta.description = v;
      else if (k === "plugin") meta.plugin = v;
    }
    return meta;
  }

  function sanitizeId(raw) {
    return String(raw || "mod").replace(/[^a-zA-Z0-9_\-.]/g, "_").replace(/^_+|_+$/g, "") || "mod";
  }

  function ensureDirs(FS, fullPath) {
    const parts = fullPath.split("/").filter(Boolean);
    let cur = "";
    for (let i = 0; i < parts.length - 1; i++) {
      cur += "/" + parts[i];
      try { FS.mkdir(cur); } catch (_) {}
    }
  }

  async function importModFolderFiles(fileList) {
    const arr = Array.from(fileList || []);
    if (arr.length === 0) return;

    /* Group by top-level folder name or find mod.ini root */
    let modId = "custom_mod";
    let stripPrefix = "";
    const firstRel = (arr[0].webkitRelativePath || arr[0].name || "").replace(/\\/g, "/");
    if (firstRel.includes("/")) {
      const top = firstRel.split("/")[0];
      modId = sanitizeId(top);
      stripPrefix = top + "/";
    }

    const filesMap = [];
    let iniText = "";
    let hasWasm = false;

    for (let i = 0; i < arr.length; i++) {
      const f = arr[i];
      let rel = (f.webkitRelativePath || f.name || "").replace(/\\/g, "/");
      if (stripPrefix && rel.startsWith(stripPrefix)) {
        rel = rel.slice(stripPrefix.length);
      }
      if (!rel || rel.startsWith(".") || rel.includes("/.")) continue;
      const ab = await f.arrayBuffer();
      const bytes = new Uint8Array(ab);
      if (rel.toLowerCase() === "mod.ini") {
        try { iniText = new TextDecoder("utf-8").decode(bytes); } catch (_) {}
      }
      if (rel.toLowerCase().endsWith(".wasm")) hasWasm = true;
      filesMap.push({ rel, bytes });
    }

    if (filesMap.length === 0) return;
    const parsed = parseModIni(iniText, modId);
    const db = await openModsDB();
    if (db) {
      await idbPut(db, parsed.id, filesMap);
      db.close();
    }

    const idx = modList.findIndex((m) => m.id === parsed.id);
    const entry = {
      id: parsed.id,
      name: parsed.name,
      author: parsed.author,
      version: parsed.version,
      description: parsed.description,
      plugin: parsed.plugin,
      hasWasm: hasWasm,
      enabled: true,
      fileCount: filesMap.length
    };
    if (idx >= 0) modList[idx] = entry;
    else modList.push(entry);

    saveMeta();
    renderModsList();
  }

  function updateBadge() {
    const badge = document.getElementById("mods-launcher-badge");
    if (!badge) return;
    const active = modList.filter((m) => m.enabled).length;
    badge.textContent = active > 0 ? `Mods (${active})` : "Mods";
  }

  function renderModsList() {
    const box = document.getElementById("mods-list-box");
    const status = document.getElementById("mods-status-text");
    if (!box) return;

    const active = modList.filter((m) => m.enabled).length;
    if (status) {
      status.textContent = modList.length === 0
        ? "Nenhum mod importado. Selecione uma pasta de mod (com mod.ini)."
        : `${modList.length} mod(s) instalado(s) • ${active} ativo(s)`;
    }

    box.innerHTML = "";
    if (modList.length === 0) {
      const empty = document.createElement("div");
      empty.style.cssText = "padding:14px;color:#9aa3b2;font-size:13px;text-align:center;";
      empty.textContent = "Compatível com mods de Windows/Linux (mod.ini, locales/*.json, overrides VFS e plugins .wasm).";
      box.appendChild(empty);
      return;
    }

    modList.forEach((m, i) => {
      const row = document.createElement("div");
      row.style.cssText = "display:flex;align-items:center;justify-content:space-between;gap:10px;padding:8px 10px;border:1px solid #2b3242;border-radius:6px;background:#151923;margin-bottom:6px;";

      const left = document.createElement("label");
      left.style.cssText = "display:flex;align-items:center;gap:8px;cursor:pointer;flex:1;min-width:0;";
      const chk = document.createElement("input");
      chk.type = "checkbox";
      chk.checked = !!m.enabled;
      chk.addEventListener("change", () => {
        m.enabled = chk.checked;
        saveMeta();
        renderModsList();
      });

      const info = document.createElement("div");
      info.style.cssText = "min-width:0;";
      const title = document.createElement("div");
      title.style.cssText = "font-weight:600;color:#f0f3f8;font-size:13px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;";
      const tag = m.hasWasm ? " [Plugin .wasm]" : (m.plugin ? " [VFS / Sem .wasm]" : " [VFS / Locale]");
      title.textContent = `${m.name} v${m.version}${tag}`;

      const sub = document.createElement("div");
      sub.style.cssText = "font-size:11px;color:#9aa3b2;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;";
      sub.textContent = `${m.author} • ${m.fileCount} arquivo(s)` + (m.description ? ` — ${m.description}` : "");

      info.appendChild(title);
      info.appendChild(sub);
      left.appendChild(chk);
      left.appendChild(info);

      const actions = document.createElement("div");
      actions.style.cssText = "display:flex;gap:4px;flex-shrink:0;";

      const btnUp = document.createElement("button");
      btnUp.type = "button";
      btnUp.className = "btn small ghost";
      btnUp.textContent = "▲";
      btnUp.title = "Subir prioridade";
      btnUp.disabled = (i === 0);
      btnUp.addEventListener("click", () => {
        if (i > 0) {
          const tmp = modList[i - 1];
          modList[i - 1] = modList[i];
          modList[i] = tmp;
          saveMeta();
          renderModsList();
        }
      });

      const btnDn = document.createElement("button");
      btnDn.type = "button";
      btnDn.className = "btn small ghost";
      btnDn.textContent = "▼";
      btnDn.title = "Descer prioridade";
      btnDn.disabled = (i === modList.length - 1);
      btnDn.addEventListener("click", () => {
        if (i < modList.length - 1) {
          const tmp = modList[i + 1];
          modList[i + 1] = modList[i];
          modList[i] = tmp;
          saveMeta();
          renderModsList();
        }
      });

      const btnDel = document.createElement("button");
      btnDel.type = "button";
      btnDel.className = "btn small ghost";
      btnDel.textContent = "✕";
      btnDel.title = "Remover mod";
      btnDel.addEventListener("click", async () => {
        const db = await openModsDB();
        if (db) { await idbDelete(db, m.id); db.close(); }
        modList.splice(i, 1);
        saveMeta();
        renderModsList();
      });

      actions.appendChild(btnUp);
      actions.appendChild(btnDn);
      actions.appendChild(btnDel);
      row.appendChild(left);
      row.appendChild(actions);
      box.appendChild(row);
    });
  }

  async function mountMods(FS) {
    try { FS.mkdir("/hm2/mods"); } catch (_) {}
    if (modList.length === 0) return 0;
    const db = await openModsDB();
    if (!db) return 0;
    let mounted = 0;
    for (let i = 0; i < modList.length; i++) {
      const m = modList[i];
      const files = await idbGet(db, m.id);
      if (!Array.isArray(files) || files.length === 0) continue;
      const base = `/hm2/mods/${m.id}`;
      try { FS.mkdir(base); } catch (_) {}
      for (let j = 0; j < files.length; j++) {
        const f = files[j];
        if (!f || !f.rel || !f.bytes) continue;
        const dst = `${base}/${f.rel}`;
        ensureDirs(FS, dst);
        const bytes = (f.bytes instanceof Uint8Array) ? f.bytes : new Uint8Array(f.bytes);
        FS.writeFile(dst, bytes);
      }
      mounted++;
    }
    db.close();
    return mounted;
  }

  function getConfigIniLines() {
    const lines = ["[mods]"];
    for (let i = 0; i < modList.length; i++) {
      const m = modList[i];
      lines.push(`mod = ${m.id}:${m.enabled ? 1 : 0}`);
    }
    lines.push("");
    return lines;
  }

  function initUI() {
    loadMeta();
    updateBadge();

    const modal     = document.getElementById("mods-modal");
    const btnOpen   = document.getElementById("btn-mods-cfg");
    const btnClose  = document.getElementById("mods-btn-close");
    const btnDone   = document.getElementById("mods-btn-done");
    const btnImport = document.getElementById("mods-btn-import");
    const dirInput  = document.getElementById("mods-dir-picker");

    if (btnOpen && modal) {
      btnOpen.addEventListener("click", () => {
        renderModsList();
        modal.classList.remove("hidden");
      });
    }
    const closeModal = () => { if (modal) modal.classList.add("hidden"); };
    if (btnClose) btnClose.addEventListener("click", closeModal);
    if (btnDone)  btnDone.addEventListener("click", closeModal);
    if (btnImport && dirInput) {
      btnImport.addEventListener("click", () => dirInput.click());
      dirInput.addEventListener("change", async () => {
        if (dirInput.files && dirInput.files.length > 0) {
          await importModFolderFiles(dirInput.files);
          dirInput.value = "";
        }
      });
    }
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", initUI);
  } else {
    initUI();
  }

  window.HM2Mods = {
    mountMods,
    getConfigIniLines,
    getList: () => modList.slice()
  };
})();
