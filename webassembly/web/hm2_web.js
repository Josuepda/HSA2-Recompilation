/* SPDX-License-Identifier: GPL-3.0-or-later */
(function () {
  "use strict";

  const btnFolderPicker = document.getElementById("btn-folder-picker");
  const dirPicker = document.getElementById("dir-picker");
  const zipPicker = document.getElementById("zip-picker");
  const lblZipPicker = document.getElementById("lbl-zip-picker");
  const btnClearCache = document.getElementById("btn-clear-cache");
  const filesStatus = document.getElementById("files-status");
  const progressWrap = document.getElementById("progress-wrap");
  const progressBar = document.getElementById("progress-bar");
  const btnLaunch = document.getElementById("btn-launch");
  const btnToggleLauncherLog = document.getElementById("btn-toggle-launcher-log");
  const consoleLog = document.getElementById("console-log");
  const optLang = document.getElementById("opt-lang");
  const optRes = document.getElementById("opt-res");
  const optAspect = document.getElementById("opt-aspect");
  const optVol = document.getElementById("opt-vol");
  const volLabel = document.getElementById("vol-label");
  const optScene = document.getElementById("opt-scene");
  const panel = document.getElementById("launcher-panel");
  const stage = document.getElementById("game-stage");
  const stageLog = document.getElementById("stage-log");
  const btnToggleLog = document.getElementById("btn-toggle-log");
  const btnToggleTouch = document.getElementById("btn-toggle-touch");
  const touchControls = document.getElementById("touch-controls");
  const canvas = document.getElementById("canvas");

  /* Detect mobile browser device */
  const isMobile = /Android|iPhone|iPad|iPod/i.test(navigator.userAgent || "") ||
                   (typeof navigator.maxTouchPoints === "number" && navigator.maxTouchPoints > 1 && window.innerWidth <= 1024);

  if (isMobile) {
    if (optRes) optRes.value = "800x600";
    if (lblZipPicker) lblZipPicker.classList.add("primary");
    if (btnFolderPicker) btnFolderPicker.classList.remove("primary");
  }

  let selectedFiles = [];
  let selectedZipFile = null;
  let selectedZipEntries = [];
  let gameRootPrefix = "";
  let cachedGameReady = false;

  function logMsg(msg) {
    consoleLog.textContent += msg + "\n";
    consoleLog.scrollTop = consoleLog.scrollHeight;
    if (stageLog) {
      stageLog.textContent += msg + "\n";
      stageLog.scrollTop = stageLog.scrollHeight;
    }
  }

  if (btnToggleLauncherLog) {
    btnToggleLauncherLog.addEventListener("click", () => {
      consoleLog.classList.toggle("hidden");
    });
  }
  if (btnToggleLog && stageLog) {
    btnToggleLog.addEventListener("click", () => {
      stageLog.classList.toggle("hidden");
    });
  }
  if (btnToggleTouch && touchControls) {
    btnToggleTouch.addEventListener("click", () => {
      touchControls.classList.toggle("hidden");
    });
  }

  optVol.addEventListener("input", () => {
    volLabel.textContent = optVol.value + "%";
  });

  canvas.addEventListener("contextmenu", (e) => e.preventDefault());
  document.getElementById("btn-pointer").addEventListener("click", () => {
    try {
      if (canvas.requestPointerLock) {
        Promise.resolve(canvas.requestPointerLock()).catch(() => {});
      }
    } catch (_) {}
    canvas.focus();
  });
  document.getElementById("btn-fullscreen").addEventListener("click", () => {
    if (canvas.requestFullscreen) canvas.requestFullscreen();
  });

  /* ==========================================================================
   * Persistent IndexedDB Game Files Cache (import ONCE, never re-unzip!)
   * ========================================================================== */
  const IDB_NAME = "hm2_game_cache_v1";
  const IDB_STORE = "files";

  function openGameDB() {
    return new Promise((resolve, reject) => {
      if (typeof indexedDB === "undefined") { resolve(null); return; }
      const req = indexedDB.open(IDB_NAME, 1);
      req.onupgradeneeded = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(IDB_STORE)) {
          db.createObjectStore(IDB_STORE);
        }
      };
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => reject(req.error);
    });
  }

  function idbPut(db, key, val) {
    return new Promise((resolve, reject) => {
      const tx = db.transaction(IDB_STORE, "readwrite");
      tx.objectStore(IDB_STORE).put(val, key);
      tx.oncomplete = () => resolve();
      tx.onerror = () => reject(tx.error);
    });
  }

  function idbGetAllKeys(db) {
    return new Promise((resolve, reject) => {
      const tx = db.transaction(IDB_STORE, "readonly");
      const req = tx.objectStore(IDB_STORE).getAllKeys();
      req.onsuccess = () => resolve(req.result || []);
      req.onerror = () => reject(req.error);
    });
  }

  function idbGet(db, key) {
    return new Promise((resolve, reject) => {
      const tx = db.transaction(IDB_STORE, "readonly");
      const req = tx.objectStore(IDB_STORE).get(key);
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => reject(req.error);
    });
  }

  function idbClear(db) {
    return new Promise((resolve, reject) => {
      const tx = db.transaction(IDB_STORE, "readwrite");
      tx.objectStore(IDB_STORE).clear();
      tx.oncomplete = () => resolve();
      tx.onerror = () => reject(tx.error);
    });
  }

  /* Validate essential files (hitman2.exe + renderer DLL) before importing/launching */
  function inspectGameFileList(relPaths, rootPrefix) {
    const pfx = (rootPrefix || "").toLowerCase();
    const norm = relPaths.map((p) => {
      const s = String(p).replace(/\\/g, "/");
      return (pfx && s.toLowerCase().startsWith(pfx)) ? s.slice(pfx.length) : s;
    });
    const hasExe = norm.some((p) => p.toLowerCase() === "hitman2.exe");
    const rootDlls = norm.filter((p) => !p.includes("/") && p.toLowerCase().endsWith(".dll"));
    const hasGL = rootDlls.some((p) => p.toLowerCase() === "renderopengl.dll");
    const hasD3D = rootDlls.some((p) => p.toLowerCase() === "renderd3d.dll");
    const hasWav = norm.some((p) => p.toLowerCase() === "streams.wav");
    const zipCount = norm.filter((p) => p.toLowerCase().endsWith(".zip")).length;
    return { hasExe, hasGL, hasD3D, hasWav, zipCount, rootDlls };
  }

  function logMissingRendererError(info, sourceLabel) {
    const dllList = info.rootDlls.length > 0 ? info.rootDlls.join(", ") : "(nenhum)";
    filesStatus.textContent = "Falta RenderOpenGL.dll / RenderD3D.dll!";
    logMsg(`[ERRO] ${sourceLabel} sem RenderOpenGL.dll / RenderD3D.dll na raiz.`);
    logMsg(`[INFO] hitman2.exe: ${info.hasExe ? "OK" : "AUSENTE"} | streams.wav: ${info.hasWav ? "OK" : "AUSENTE"} | .ZIP: ${info.zipCount}`);
    logMsg(`[INFO] .dll encontrados na raiz (${info.rootDlls.length}): ${dllList}`);
    logMsg("[DICA] Se o WebView omitiu ficheiros .dll/.ini/.cfg ao ler a pasta, use 'Selecionar ZIP' (importa uma vez e guarda no cache).");
    consoleLog.classList.remove("hidden");
  }

  async function checkSavedGameCache() {
    try {
      const db = await openGameDB();
      if (!db) {
        filesStatus.textContent = "Selecione a pasta ou ZIP do jogo";
        return;
      }
      const keys = await idbGetAllKeys(db);
      db.close();
      if (keys.length === 0) {
        cachedGameReady = false;
        filesStatus.textContent = isMobile
          ? "Toque em Selecionar Pasta ou ZIP (só 1 vez)"
          : "Selecione a pasta ou ZIP do jogo";
        return;
      }
      const info = inspectGameFileList(keys, "");
      if (info.hasExe && (info.hasGL || info.hasD3D)) {
        cachedGameReady = true;
        filesStatus.textContent = `Jogo guardado (${keys.length} arquivos) — pronto para jogar!`;
        btnLaunch.disabled = false;
        if (btnClearCache) btnClearCache.classList.remove("hidden");
        logMsg(`[CACHE] ${keys.length} arquivos guardados (DLLs na raiz: ${info.rootDlls.join(", ")}).`);
      } else if (info.hasExe) {
        cachedGameReady = false;
        btnLaunch.disabled = true;
        if (btnClearCache) btnClearCache.classList.remove("hidden");
        logMissingRendererError(info, `Cache (${keys.length} arquivos)`);
      } else {
        cachedGameReady = false;
        filesStatus.textContent = isMobile
          ? "Toque em Selecionar Pasta ou ZIP (só 1 vez)"
          : "Selecione a pasta ou ZIP do jogo";
      }
    } catch (_) {
      filesStatus.textContent = "Selecione a pasta ou ZIP do jogo";
    }
  }

  if (btnClearCache) {
    btnClearCache.addEventListener("click", async () => {
      try {
        const db = await openGameDB();
        if (db) { await idbClear(db); db.close(); }
      } catch (_) {}
      cachedGameReady = false;
      selectedFiles = [];
      selectedZipFile = null;
      selectedZipEntries = [];
      btnLaunch.disabled = true;
      btnClearCache.classList.add("hidden");
      filesStatus.textContent = "Cache limpo. Selecione a pasta ou ZIP do jogo.";
      logMsg("[CACHE] Arquivos guardados removidos.");
    });
  }

  /* ==========================================================================
   * Folder Selection (showDirectoryPicker + webkitdirectory fallback)
   * ========================================================================== */
  async function collectDirHandleFiles(dirHandle, prefix, outList) {
    for await (const [name, handle] of dirHandle.entries()) {
      const rel = prefix ? `${prefix}/${name}` : name;
      if (handle.kind === "directory") {
        await collectDirHandleFiles(handle, rel, outList);
      } else if (handle.kind === "file") {
        const f = await handle.getFile();
        outList.push({ file: f, relPath: rel });
      }
    }
  }

  function applySelectedFileList(fileEntries) {
    selectedZipFile = null;
    selectedZipEntries = [];
    selectedFiles = fileEntries;
    if (selectedFiles.length === 0) {
      if (!cachedGameReady) btnLaunch.disabled = true;
      filesStatus.textContent = "Nenhum arquivo selecionado";
      return;
    }
    const exeEntry = selectedFiles.find((e) => e.relPath.toLowerCase().endsWith("/hitman2.exe") || e.relPath.toLowerCase() === "hitman2.exe");
    if (!exeEntry) {
      if (!cachedGameReady) btnLaunch.disabled = true;
      filesStatus.textContent = "hitman2.exe não encontrado na pasta";
      logMsg("[AVISO] hitman2.exe não encontrado na pasta selecionada.");
      consoleLog.classList.remove("hidden");
      return;
    }
    const idx = exeEntry.relPath.toLowerCase().lastIndexOf("hitman2.exe");
    gameRootPrefix = (idx > 0) ? exeEntry.relPath.slice(0, idx) : "";
    const info = inspectGameFileList(selectedFiles.map((e) => e.relPath), gameRootPrefix);
    if (!info.hasGL && !info.hasD3D) {
      cachedGameReady = false;
      btnLaunch.disabled = true;
      logMissingRendererError(info, `Pasta (${selectedFiles.length} arquivos)`);
      return;
    }
    cachedGameReady = false;
    filesStatus.textContent = `Pasta válida: ${selectedFiles.length} arquivos (${info.zipCount} .ZIP)`;
    btnLaunch.disabled = false;
    logMsg(`[OK] Pasta válida (${selectedFiles.length} arquivos, ${info.zipCount} .ZIP, raiz="${gameRootPrefix || "./"}", DLLs: ${info.rootDlls.join(", ")}).`);
  }

  if (btnFolderPicker) {
    btnFolderPicker.addEventListener("click", async () => {
      /* On desktop/Windows WebView2, webkitdirectory preserves .dll/.ini/.cfg files
         (confirmed working), whereas showDirectoryPicker silently omits them. */
      if (!isMobile) {
        dirPicker.click();
        return;
      }
      if (typeof window.showDirectoryPicker === "function") {
        try {
          const dirHandle = await window.showDirectoryPicker({ mode: "read" });
          filesStatus.textContent = "Lendo pasta...";
          const list = [];
          await collectDirHandleFiles(dirHandle, dirHandle.name, list);
          applySelectedFileList(list);
          return;
        } catch (err) {
          if (err && err.name === "AbortError") return;
          /* Fall through to webkitdirectory input if WebView blocked showDirectoryPicker */
        }
      }
      dirPicker.click();
    });
  }

  dirPicker.addEventListener("change", () => {
    const raw = Array.from(dirPicker.files || []);
    const list = raw.map((f) => ({
      file: f,
      relPath: (f.webkitRelativePath || f.name).replace(/\\/g, "/")
    }));
    applySelectedFileList(list);
  });

  /* ==========================================================================
   * Streaming ZIP Parser (File.slice() + DecompressionStream — Low-RAM safe!)
   * ========================================================================== */
  function readU16(dv, off) { return dv.getUint16(off, true); }
  function readU32(dv, off) { return dv.getUint32(off, true); }

  async function parseZipCentralDirectory(file) {
    const tailLen = Math.min(file.size, 65557);
    const tailBuf = await file.slice(file.size - tailLen, file.size).arrayBuffer();
    const tailDv = new DataView(tailBuf);
    let eocdOff = -1;
    for (let i = tailLen - 22; i >= 0; i--) {
      if (readU32(tailDv, i) === 0x06054b50) { eocdOff = i; break; }
    }
    if (eocdOff < 0) throw new Error("Arquivo ZIP inválido (EOCD não encontrado).");
    const totalEntries = readU16(tailDv, eocdOff + 10);
    const cdSize = readU32(tailDv, eocdOff + 12);
    const cdOffset = readU32(tailDv, eocdOff + 16);
    if (totalEntries === 0 || cdSize === 0 || cdOffset + cdSize > file.size) {
      throw new Error("Diretório central do ZIP inválido ou ZIP64 não suportado.");
    }
    const cdBuf = await file.slice(cdOffset, cdOffset + cdSize).arrayBuffer();
    const cdDv = new DataView(cdBuf);
    const dec = new TextDecoder("utf-8");
    const entries = [];
    let p = 0;
    for (let i = 0; i < totalEntries && p + 46 <= cdSize; i++) {
      if (readU32(cdDv, p) !== 0x02014b50) break;
      const method = readU16(cdDv, p + 10);
      const compSize = readU32(cdDv, p + 20);
      const uncompSize = readU32(cdDv, p + 24);
      const nameLen = readU16(cdDv, p + 28);
      const extraLen = readU16(cdDv, p + 30);
      const commentLen = readU16(cdDv, p + 32);
      const localHdrOff = readU32(cdDv, p + 42);
      const nameBytes = new Uint8Array(cdBuf, p + 46, nameLen);
      const rawName = dec.decode(nameBytes).replace(/\\/g, "/");
      p += 46 + nameLen + extraLen + commentLen;
      if (!rawName || rawName.endsWith("/")) continue;
      entries.push({ name: rawName, method, compSize, uncompSize, localHdrOff });
    }
    return entries;
  }

  async function extractZipEntryBytes(file, entry) {
    const lhBuf = await file.slice(entry.localHdrOff, entry.localHdrOff + 30).arrayBuffer();
    const lhDv = new DataView(lhBuf);
    if (readU32(lhDv, 0) !== 0x04034b50) {
      throw new Error(`Cabeçalho inválido para ${entry.name}`);
    }
    const nameLen = readU16(lhDv, 26);
    const extraLen = readU16(lhDv, 28);
    const dataStart = entry.localHdrOff + 30 + nameLen + extraLen;
    const compBlob = file.slice(dataStart, dataStart + entry.compSize);
    if (entry.method === 0) {
      return new Uint8Array(await compBlob.arrayBuffer());
    }
    if (entry.method === 8) {
      if (typeof DecompressionStream !== "function") {
        throw new Error("Este WebView não suporta Deflate. Use ZIP sem compressão (Store).");
      }
      const ds = new DecompressionStream("deflate-raw");
      const decompStream = compBlob.stream().pipeThrough(ds);
      const ab = await new Response(decompStream).arrayBuffer();
      return new Uint8Array(ab);
    }
    throw new Error(`Método ZIP não suportado (${entry.method}) em ${entry.name}.`);
  }

  if (zipPicker) {
    zipPicker.addEventListener("change", async () => {
      const f = (zipPicker.files && zipPicker.files[0]) ? zipPicker.files[0] : null;
      selectedFiles = [];
      selectedZipFile = null;
      selectedZipEntries = [];
      if (!f) {
        if (!cachedGameReady) btnLaunch.disabled = true;
        filesStatus.textContent = "Nenhum ZIP selecionado";
        return;
      }
      try {
        filesStatus.textContent = "Lendo índice do ZIP...";
        const entries = await parseZipCentralDirectory(f);
        const exeEntry = entries.find((e) => e.name.toLowerCase().endsWith("/hitman2.exe") || e.name.toLowerCase() === "hitman2.exe");
        if (!exeEntry) {
          if (!cachedGameReady) btnLaunch.disabled = true;
          filesStatus.textContent = "hitman2.exe não encontrado no ZIP";
          logMsg("[AVISO] hitman2.exe não encontrado dentro do ZIP.");
          consoleLog.classList.remove("hidden");
          return;
        }
        const idx = exeEntry.name.toLowerCase().lastIndexOf("hitman2.exe");
        gameRootPrefix = (idx > 0) ? exeEntry.name.slice(0, idx) : "";
        const info = inspectGameFileList(entries.map((e) => e.name), gameRootPrefix);
        if (!info.hasGL && !info.hasD3D) {
          cachedGameReady = false;
          btnLaunch.disabled = true;
          logMissingRendererError(info, `ZIP (${f.name}, ${entries.length} arquivos)`);
          return;
        }
        selectedZipFile = f;
        selectedZipEntries = entries;
        cachedGameReady = false;
        filesStatus.textContent = `ZIP válido: ${entries.length} arquivos (${info.zipCount} .ZIP)`;
        btnLaunch.disabled = false;
        logMsg(`[OK] ZIP válido (${f.name}, ${(f.size / (1024 * 1024)).toFixed(1)} MB, ${entries.length} arquivos, DLLs: ${info.rootDlls.join(", ")}). Será guardado na app.`);
      } catch (err) {
        if (!cachedGameReady) btnLaunch.disabled = true;
        filesStatus.textContent = "Erro ao ler ZIP";
        logMsg("[ERRO] " + (err && err.message ? err.message : err));
        consoleLog.classList.remove("hidden");
      }
    });
  }

  /* ==========================================================================
   * Virtual FS Mounting + One-Time Persistence
   * ========================================================================== */
  function ensureDirs(FS, fullPath) {
    const parts = fullPath.split("/").filter(Boolean);
    let cur = "";
    for (let i = 0; i < parts.length - 1; i++) {
      cur += "/" + parts[i];
      try { FS.mkdir(cur); } catch (_) {}
    }
  }

  function stripRootPrefix(relPath) {
    if (gameRootPrefix && relPath.startsWith(gameRootPrefix)) {
      return relPath.slice(gameRootPrefix.length);
    }
    const idx = relPath.indexOf("/");
    return idx >= 0 ? relPath.slice(idx + 1) : relPath;
  }

  function shouldSkipFile(relPath) {
    const baseName = relPath.split("/").pop().toLowerCase();
    return baseName.endsWith(".pdb") || baseName.endsWith(".dmp") ||
           baseName.endsWith(".bak") || baseName === "thumbs.db" || baseName === ".ds_store";
  }

  async function mountLocales(FS) {
    const langs = isMobile ? [optLang.value || "pt", "en"] : ["en", "pt", "es", "fr", "de", "it"];
    try { FS.mkdir("/hm2/locales"); } catch (_) {}
    for (const code of langs) {
      try {
        const res = await fetch(`locales/${code}.json`);
        if (res.ok) {
          const bytes = new Uint8Array(await res.arrayBuffer());
          FS.writeFile(`/hm2/locales/${code}.json`, bytes);
        }
      } catch (_) {}
    }
  }

  async function mountGameFiles(FS) {
    try { FS.mkdir("/hm2/game_files"); } catch (_) {}
    progressWrap.classList.remove("hidden");

    const params = new URLSearchParams(window.location.search);
    let db = null;
    try { db = await openGameDB(); } catch (_) {}

    /* Case 1: Already saved in IndexedDB (instant load, no re-unzip!) */
    if (cachedGameReady && db) {
      const keys = await idbGetAllKeys(db);
      filesStatus.textContent = `Carregando jogo guardado (0/${keys.length})...`;
      for (let i = 0; i < keys.length; i++) {
        const rel = String(keys[i]);
        const val = await idbGet(db, rel);
        if (val) {
          const dst = `/hm2/game_files/${rel}`;
          ensureDirs(FS, dst);
          const bytes = (val instanceof Uint8Array) ? val : new Uint8Array(val);
          FS.writeFile(dst, bytes, { canOwn: true });
        }
        if ((i & 7) === 0 || i + 1 === keys.length) {
          progressBar.style.width = Math.round(((i + 1) / keys.length) * 100) + "%";
          filesStatus.textContent = `Carregando jogo guardado (${i + 1}/${keys.length})...`;
          await new Promise((r) => setTimeout(r, 0));
        }
      }
      db.close();
      return;
    }

    /* Case 2: Importing from a single ZIP (save each file once to IndexedDB + mount) */
    if (selectedZipFile && selectedZipEntries.length > 0) {
      if (db) await idbClear(db);
      const total = selectedZipEntries.length;
      const zf = selectedZipFile;
      for (let i = 0; i < total; i++) {
        const entry = selectedZipEntries[i];
        selectedZipEntries[i] = null;
        if (!entry || shouldSkipFile(entry.name)) continue;
        const rel = stripRootPrefix(entry.name);
        const buf = await extractZipEntryBytes(zf, entry);
        if (db) {
          try { await idbPut(db, rel, buf); } catch (_) {}
        }
        const dst = `/hm2/game_files/${rel}`;
        ensureDirs(FS, dst);
        FS.writeFile(dst, buf, { canOwn: true });
        if (buf.byteLength >= 2 * 1024 * 1024 || (i & 7) === 0 || i + 1 === total) {
          progressBar.style.width = Math.round(((i + 1) / total) * 100) + "%";
          filesStatus.textContent = `Importando e guardando (${i + 1}/${total})...`;
          await new Promise((r) => setTimeout(r, 0));
        }
      }
      selectedZipFile = null;
      selectedZipEntries = [];
      try { if (zipPicker) zipPicker.value = ""; } catch (_) {}
      if (db) db.close();
      cachedGameReady = true;
      return;
    }

    /* Case 3: Devtest manifest (local testing only) */
    if (selectedFiles.length === 0 && params.get("devtest") === "1") {
      if (db) db.close();
      const mRes = await fetch("/__dev_manifest.json");
      if (mRes.ok) {
        const list = await mRes.json();
        for (let i = 0; i < list.length; i++) {
          const rel = list[i];
          const dst = `/hm2/game_files/${rel}`;
          ensureDirs(FS, dst);
          const fRes = await fetch("/__dev_files/" + rel.split("/").map(encodeURIComponent).join("/"));
          if (fRes.ok) {
            const buf = new Uint8Array(await fRes.arrayBuffer());
            FS.writeFile(dst, buf, { canOwn: true });
          }
          if ((i & 7) === 0 || i + 1 === list.length) {
            progressBar.style.width = Math.round(((i + 1) / list.length) * 100) + "%";
          }
        }
        return;
      }
    }

    /* Case 4: Importing from selected folder (save each file once to IndexedDB + mount) */
    if (db) await idbClear(db);
    const total = selectedFiles.length;
    for (let i = 0; i < total; i++) {
      const item = selectedFiles[i];
      selectedFiles[i] = null;
      if (!item || !item.file || shouldSkipFile(item.relPath)) continue;
      const rel = stripRootPrefix(item.relPath);
      const ab = await item.file.arrayBuffer();
      const buf = new Uint8Array(ab);
      if (db) {
        try { await idbPut(db, rel, buf); } catch (_) {}
      }
      const dst = `/hm2/game_files/${rel}`;
      ensureDirs(FS, dst);
      FS.writeFile(dst, buf, { canOwn: true });
      if (ab.byteLength >= 2 * 1024 * 1024 || (i & 7) === 0 || i + 1 === total) {
        progressBar.style.width = Math.round(((i + 1) / total) * 100) + "%";
        filesStatus.textContent = `Importando e guardando (${i + 1}/${total})...`;
        await new Promise((r) => setTimeout(r, 0));
      }
    }
    selectedFiles = [];
    try { dirPicker.value = ""; } catch (_) {}
    if (db) db.close();
    cachedGameReady = true;
  }

  function writeConfigIni(FS) {
    const [w, h] = optRes.value.split("x").map((n) => parseInt(n, 10) || 1280);
    canvas.width = w;
    canvas.height = h;
    const ini = [
      "[display]",
      `width = ${w}`,
      `height = ${h}`,
      `aspect_mode = ${optAspect.value}`,
      "render_api = webgl2",
      "vsync = 1",
      "fps_limit = 0",
      "",
      "[localization_and_audio]",
      `language = ${optLang.value}`,
      `master_volume = ${optVol.value}`,
      "",
      "[paths]",
      "game_dir = /hm2/game_files",
      "locales_dir = /hm2/locales",
      "mods_dir = /hm2/mods",
      ""
    ];
    if (window.HM2Mods && typeof window.HM2Mods.getConfigIniLines === "function") {
      ini.push(...window.HM2Mods.getConfigIniLines());
    }
    FS.writeFile("/hm2/user_data/hm2_config.ini", ini.join("\n"));
  }

  /* ==========================================================================
   * Virtual Multi-Touch Controls (Analog Stick + Look Pad + Action Buttons)
   * Dispatches real KeyboardEvent / MouseEvent directly to the engine listeners!
   * ========================================================================== */
  function dispatchKey(code, down) {
    const ev = new KeyboardEvent(down ? "keydown" : "keyup", {
      code: code,
      key: code === "Escape" ? "Escape" : code.replace("Key", "").toLowerCase(),
      bubbles: true,
      cancelable: true
    });
    window.dispatchEvent(ev);
  }

  function dispatchMouseBtn(button, down) {
    const ev = new MouseEvent(down ? "mousedown" : "mouseup", {
      button: button,
      buttons: down ? (button === 2 ? 2 : 1) : 0,
      bubbles: true,
      cancelable: true
    });
    canvas.dispatchEvent(ev);
  }

  function dispatchMouseMoveDelta(dx, dy, clientX, clientY) {
    const ev = new MouseEvent("mousemove", {
      clientX: clientX,
      clientY: clientY,
      bubbles: true,
      cancelable: true
    });
    try { Object.defineProperty(ev, "movementX", { value: dx }); } catch (_) {}
    try { Object.defineProperty(ev, "movementY", { value: dy }); } catch (_) {}
    document.dispatchEvent(ev);
  }

  function initVirtualTouchControls() {
    if (window._hm2TouchInit || !touchControls) return;
    window._hm2TouchInit = true;

    const stickZone = document.getElementById("tc-stick-zone");
    const stickBase = document.getElementById("tc-stick-base");
    const stickKnob = document.getElementById("tc-stick-knob");
    const lookZone = document.getElementById("touch-look-zone");

    /* Left Analog Stick -> WASD */
    let stickId = null, sx0 = 0, sy0 = 0;
    const keyState = { KeyW: false, KeyA: false, KeyS: false, KeyD: false };
    function setStickKey(code, want) {
      if (keyState[code] !== want) {
        keyState[code] = want;
        dispatchKey(code, want);
      }
    }
    function updateStick(tx, ty) {
      const maxR = 44;
      let dx = tx - sx0, dy = ty - sy0;
      const dist = Math.hypot(dx, dy);
      if (dist > maxR) { dx = (dx / dist) * maxR; dy = (dy / dist) * maxR; }
      stickKnob.style.transform = `translate(${dx}px, ${dy}px)`;
      const dead = 12;
      setStickKey("KeyW", dy < -dead);
      setStickKey("KeyS", dy > dead);
      setStickKey("KeyA", dx < -dead);
      setStickKey("KeyD", dx > dead);
    }
    function resetStick() {
      stickId = null;
      stickKnob.style.transform = "translate(0px, 0px)";
      setStickKey("KeyW", false);
      setStickKey("KeyS", false);
      setStickKey("KeyA", false);
      setStickKey("KeyD", false);
    }
    stickZone.addEventListener("touchstart", (e) => {
      if (stickId !== null) return;
      const t = e.changedTouches[0];
      stickId = t.identifier;
      const r = stickBase.getBoundingClientRect();
      sx0 = r.left + r.width / 2;
      sy0 = r.top + r.height / 2;
      updateStick(t.clientX, t.clientY);
      e.preventDefault();
    }, { passive: false });
    stickZone.addEventListener("touchmove", (e) => {
      for (const t of e.changedTouches) {
        if (t.identifier === stickId) {
          updateStick(t.clientX, t.clientY);
          e.preventDefault();
        }
      }
    }, { passive: false });
    const onStickEnd = (e) => {
      for (const t of e.changedTouches) {
        if (t.identifier === stickId) resetStick();
      }
    };
    stickZone.addEventListener("touchend", onStickEnd, { passive: true });
    stickZone.addEventListener("touchcancel", onStickEnd, { passive: true });

    /* Right / Fullscreen Touch Look Pad + Tap-to-Click for Menus */
    let lookId = null, lx = 0, ly = 0, startX = 0, startY = 0, moved = false;
    const sens = 1.6;
    lookZone.addEventListener("touchstart", (e) => {
      if (lookId !== null) return;
      const t = e.changedTouches[0];
      lookId = t.identifier;
      lx = startX = t.clientX;
      ly = startY = t.clientY;
      moved = false;
      dispatchMouseMoveDelta(0, 0, t.clientX, t.clientY);
      e.preventDefault();
    }, { passive: false });
    lookZone.addEventListener("touchmove", (e) => {
      for (const t of e.changedTouches) {
        if (t.identifier === lookId) {
          const dx = Math.round((t.clientX - lx) * sens);
          const dy = Math.round((t.clientY - ly) * sens);
          if (Math.hypot(t.clientX - startX, t.clientY - startY) > 8) moved = true;
          lx = t.clientX;
          ly = t.clientY;
          dispatchMouseMoveDelta(dx, dy, t.clientX, t.clientY);
          e.preventDefault();
        }
      }
    }, { passive: false });
    const onLookEnd = (e) => {
      for (const t of e.changedTouches) {
        if (t.identifier === lookId) {
          if (!moved) {
            dispatchMouseMoveDelta(0, 0, t.clientX, t.clientY);
            dispatchMouseBtn(0, true);
            setTimeout(() => dispatchMouseBtn(0, false), 65);
          }
          lookId = null;
        }
      }
    };
    lookZone.addEventListener("touchend", onLookEnd, { passive: true });
    lookZone.addEventListener("touchcancel", onLookEnd, { passive: true });

    /* Virtual Action Buttons */
    function bindHoldKey(id, code) {
      const el = document.getElementById(id);
      if (!el) return;
      const down = (e) => { e.preventDefault(); el.classList.add("active"); dispatchKey(code, true); };
      const up   = (e) => { e.preventDefault(); el.classList.remove("active"); dispatchKey(code, false); };
      el.addEventListener("touchstart", down, { passive: false });
      el.addEventListener("touchend", up, { passive: false });
      el.addEventListener("touchcancel", up, { passive: false });
      el.addEventListener("mousedown", down);
      el.addEventListener("mouseup", up);
      el.addEventListener("mouseleave", up);
    }
    function bindHoldMouse(id, btn) {
      const el = document.getElementById(id);
      if (!el) return;
      const down = (e) => { e.preventDefault(); el.classList.add("active"); dispatchMouseBtn(btn, true); };
      const up   = (e) => { e.preventDefault(); el.classList.remove("active"); dispatchMouseBtn(btn, false); };
      el.addEventListener("touchstart", down, { passive: false });
      el.addEventListener("touchend", up, { passive: false });
      el.addEventListener("touchcancel", up, { passive: false });
      el.addEventListener("mousedown", down);
      el.addEventListener("mouseup", up);
      el.addEventListener("mouseleave", up);
    }

    bindHoldKey("tc-esc", "Escape");
    bindHoldKey("tc-crouch", "KeyC");
    bindHoldKey("tc-use", "KeyE");
    bindHoldMouse("tc-fire", 0);
    bindHoldMouse("tc-aim", 2);
    bindHoldMouse("tc-click", 0);
  }

  /* ==========================================================================
   * Launch Engine
   * ========================================================================== */
  btnLaunch.addEventListener("click", async () => {
    const hasSAB = !!(window.crossOriginIsolated && typeof SharedArrayBuffer !== "undefined");
    btnLaunch.disabled = true;

    const [initW, initH] = optRes.value.split("x").map((n) => parseInt(n, 10) || 1280);
    canvas.width = initW;
    canvas.height = initH;

    if (hasSAB && typeof OffscreenCanvas !== "undefined") {
      if (!window._hm2BmpCtx) {
        window._hm2BmpCtx = canvas.getContext("bitmaprenderer");
      }
      if (!window._hm2WorkerHooked && typeof window.Worker === "function") {
        window._hm2WorkerHooked = true;
        const OrigWorker = window.Worker;
        window.Worker = function (url, opts) {
          const w = new OrigWorker(url, opts);
          w.addEventListener("message", (e) => {
            const d = e.data;
            if (!d) return;
            if (d.cmd === "hm2_present" && d.bmp) {
              try {
                if (window._hm2BmpCtx) window._hm2BmpCtx.transferFromImageBitmap(d.bmp);
                else d.bmp.close();
              } catch (_) {}
              e.stopImmediatePropagation();
            } else if (d.cmd === "hm2_resize" && d.w > 0 && d.h > 0) {
              if (canvas.width !== d.w || canvas.height !== d.h) {
                canvas.width = d.w;
                canvas.height = d.h;
              }
              e.stopImmediatePropagation();
            }
          });
          return w;
        };
        window.Worker.prototype = OrigWorker.prototype;
      }
    }

    try {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (AC && !window._hm2PreAudioCtx) {
        window._hm2PreAudioCtx = new AC({ latencyHint: "interactive" });
      }
      const actx = window._hm2PreAudioCtx;
      if (actx) {
        if (actx.state === "suspended") actx.resume().catch(() => {});
        const silBuf = actx.createBuffer(1, 1, actx.sampleRate || 48000);
        const silSrc = actx.createBufferSource();
        silSrc.buffer = silBuf;
        silSrc.connect(actx.destination);
        silSrc.start(0);
      }
    } catch (_) {}

    logMsg("[WASM] Carregando hm2_recomp.wasm...");

    const bust = Date.now();
    window.Module = {
      noInitialRun: true,
      canvas: canvas,
      locateFile: (path) => `${path}?v=${bust}`,
      print: (t) => logMsg(t),
      printErr: (t) => {
        logMsg("[ERR] " + t);
        if (stageLog) stageLog.classList.remove("hidden");
      },
      onAbort: (what) => {
        logMsg("[ABORT] " + what);
        if (stageLog) stageLog.classList.remove("hidden");
      },
      onRuntimeInitialized: async () => {
        const FS = window.Module.FS;
        const IDBFS = window.Module.IDBFS;
        try { FS.mkdir("/hm2"); } catch (_) {}
        try { FS.mkdir("/hm2/mods"); } catch (_) {}
        try { FS.mkdir("/hm2/user_data"); } catch (_) {}
        try {
          FS.mount(IDBFS, {}, "/hm2/user_data");
          await new Promise((res) => FS.syncfs(true, () => res()));
        } catch (_) {}

        logMsg("[FS] Montando traduções, mods e arquivos do jogo...");
        await mountLocales(FS);
        if (window.HM2Mods && typeof window.HM2Mods.mountMods === "function") {
          const mCount = await window.HM2Mods.mountMods(FS);
          if (mCount > 0) logMsg(`[MODS] ${mCount} mod(s) montado(s) em /hm2/mods/`);
        }
        await mountGameFiles(FS);
        writeConfigIni(FS);

        window._hm2FsDirty = false;
        setInterval(() => {
          if (window._hm2FsDirty) {
            window._hm2FsDirty = false;
            try { FS.syncfs(false, () => {}); } catch (_) {}
          }
        }, 15000);

        panel.classList.add("hidden");
        stage.classList.remove("hidden");
        initVirtualTouchControls();
        if (window.HM2Gamepad) window.HM2Gamepad.setEngineActive(true);
        if (isMobile && touchControls) {
          touchControls.classList.remove("hidden");
        }
        canvas.focus();

        const args = ["--api", "webgl2"];
        const sc = optScene.value.trim();
        if (sc) args.push("--boot-scene", sc);
        try {
          const rc = window.Module.callMain(args);
          if (rc !== 0 && stageLog) {
            logMsg(`[WASM] callMain retornou código ${rc}`);
            stageLog.classList.remove("hidden");
          }
        } catch (err) {
          if (err && err.name !== "ExitStatus") {
            logMsg("[EXC] " + (err.message || err));
            if (stageLog) stageLog.classList.remove("hidden");
          }
        }
      }
    };

    const s = document.createElement("script");
    s.src = `hm2_recomp.js?v=${bust}`;
    document.body.appendChild(s);
  });

  /* Check persistent IndexedDB cache on startup */
  checkSavedGameCache();

  const urlParams = new URLSearchParams(window.location.search);
  if (urlParams.get("devtest") === "1") {
    const scParam = urlParams.get("scene");
    if (scParam) optScene.value = scParam;
    btnLaunch.disabled = false;
    setTimeout(() => btnLaunch.click(), 300);
  }
})();
