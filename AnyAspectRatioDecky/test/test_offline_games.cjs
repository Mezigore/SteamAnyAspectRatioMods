const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const test = require("node:test");
const ts = require("typescript");
const i18n = require("./i18n_stub.cjs");

function harness(report) {
  const states = [report];
  let hook = 0;
  let modal;
  const calls = [];
  const cache = new Map();
  const element = (type, props) => ({ type, props: props || {} });
  const react = {
    useState(initial) {
      const index = hook++;
      if (!(index in states)) states[index] = initial;
      return [states[index], (value) => {
        states[index] = typeof value === "function" ? value(states[index]) : value;
      }];
    },
    useRef(initial) {
      const index = hook++;
      if (!(index in states)) states[index] = { current: initial };
      return states[index];
    },
    useEffect() { hook++; },
    useSyncExternalStore: (_subscribe, getSnapshot) => getSnapshot(),
  };
  const ui = new Proxy({}, {
    get: (_, name) => name === "showModal" ? (node, _parent, options) => {
      modal = { node, options };
      return { Close() { options?.fnOnClose?.(); } };
    } : name,
  });
  function load(file) {
    if (cache.has(file)) return cache.get(file);
    const module = { exports: {} };
    cache.set(file, module.exports);
    const code = ts.transpileModule(fs.readFileSync(file, "utf8"), {
      compilerOptions: {
        module: ts.ModuleKind.CommonJS,
        target: ts.ScriptTarget.ES2020,
        jsx: ts.JsxEmit.ReactJSX,
      },
    }).outputText;
    vm.runInNewContext(code, {
      module, exports: module.exports,
      require(name) {
        if (name === "react") return react;
        if (name === "react/jsx-runtime") return { jsx: element, jsxs: element, Fragment: "Fragment" };
        if (name === "@decky/ui") return ui;
        if (name === "@decky/api") return { openFilePicker: async () => { throw new Error("dismissed"); } };
        if (name === "react-markdown") return { __esModule: true, default: "ReactMarkdown" };
        if (name.endsWith("/callables")) return {
          setModApplied: async (...args) => {
            calls.push(args);
            return { conflicting_files: [] };
          },
          scanSupportedGames: async () => report,
        };
        if (name.endsWith("/steamLaunchOptions")) return {};
        if (name.endsWith("/i18n")) return i18n;
        if (name.startsWith(".")) {
          const base = path.resolve(path.dirname(file), name);
          return load([".tsx", ".ts"].map((ext) => base + ext).find(fs.existsSync));
        }
        throw new Error(`Unexpected import: ${name}`);
      },
    });
    cache.set(file, module.exports);
    return module.exports;
  }
  const src = path.join(__dirname, "..", "src");
  return {
    load: (relative) => load(path.join(src, relative)),
    render() {
      hook = 0;
      return this.load("components/views/GamesTab.tsx").default({});
    },
    get modal() { return modal; },
    calls,
  };
}

function nodes(node, type) {
  if (!node || typeof node !== "object") return [];
  if (Array.isArray(node)) return node.flatMap((child) => nodes(child, type));
  if (typeof node.type === "function") return nodes(node.type(node.props), type);
  return [
    ...(node.type === type ? [node] : []),
    ...nodes(node.props?.children, type),
  ];
}

function game(offline) {
  return {
    mod_id: "elden-ring", mod_name: "Elden Ring - Fix", app_name: "Elden Ring", steam_app_id: "1245620",
    game_path: "game", file_status: "not_detected", files_present: [], files_missing: [],
    mod_files: [], wine_dll_overrides: [], source_kind: "archive", offline_only: offline,
  };
}

test("log lines of every mod and of the plugin are split into date, time, level and text", () => {
  const { parseLog, LogText } = harness().load("components/views/LogText.tsx");
  const parsed = (line) => { const { date, time, level, text } = parseLog(line)[0]; return [date, time, level, text]; };
  const DAY = "2026-12-29";
  for (const [line, expected] of [
    [`[${DAY} 10:13:53.096] [MGS4_ARFix] [info] MGS4_ARFix 1.0.0`, [DAY, "10:13:53", "info", "MGS4_ARFix 1.0.0"]],
    [`[${DAY} 10:13:53.096] [KH3_ARFix] [warning] [dllmain.cpp:491] Render target fit: not found.`, [DAY, "10:13:53", "warning", "Render target fit: not found."]],
    [`[${DAY} 10:13:53] [info] Config Parse: [FOV]: FOVPercent = 100`, [DAY, "10:13:53", "info", "Config Parse: [FOV]: FOVPercent = 100"]],
    [`[${DAY} 10:13:53] [error] Hook failed`, [DAY, "10:13:53", "error", "Hook failed"]],
    ["[23:22:13] Enabled 1, Resolution 1280x800", ["", "23:22:13", "info", "Enabled 1, Resolution 1280x800"]],
    ["18:04:59.104 installed", ["", "18:04:59", "info", "installed"]],
    [`${DAY} 11:13:13,283 WARNING Steam library is unavailable: /run/media/x`, [DAY, "11:13:13", "warning", "Steam library is unavailable: /run/media/x"]],
    [`${DAY} 11:13:13,283 INFO Checking Halo: The Master Chief Collection`, [DAY, "11:13:13", "info", "Checking Halo: The Master Chief Collection"]],
    ["Information about errors", ["", "", "info", "Information about errors"]],
    ["[AspectRatio] Width = 4", ["", "", "info", "[AspectRatio] Width = 4"]],
  ]) assert.deepEqual([...parsed(line)], expected, line);

  const details = parseLog(`${DAY} 10:00:00,1 ERROR Scan failed\r\nTraceback:\r\n\r\n${DAY} 10:00:01,1 INFO Next`);
  assert.deepEqual(details.map(({ level, text }) => [level, text]).join(), "error,Scan failed,error,Traceback:,info,Next");
  const shown = JSON.stringify(LogText({ text: `[${DAY} 10:00:00] [info] a\n[${DAY} 10:00:01] [info] ----------\n[2026-12-30 10:00:00] [debug] b` }));
  assert.equal(shown.split(DAY).length - 1, 1, "each date once");
  assert.ok(shown.includes("2026-12-30") && !shown.includes("-----"));
  assert.equal(parseLog("").length, 0);
});

test("the Readme, Log and Edit pages show version, author and folder, and never claim an unknown version", () => {
  const { GameDetails } = harness().load("components/views/GameDetails.tsx");
  const words = (node) => (Array.isArray(node) ? node.map(words).join("") : node && typeof node === "object" ? words(node.props.children) : node || "");
  const shown = (extra, view) => nodes(GameDetails({
    game: { ...game(false), game_path: "/games/Example", ...extra }, view, readme: { content: "", loading: false }, logs: [],
    ini: { lines: [], loaded: true, exists: false, saving: false, status: "" }, onBack() {}, onIniCommit() {},
  }), "div").map(words);
  const present = { files_present: ["Fix.asi"], mod_version: "1.1.0", mod_authors: ["TLin-Y", "rebtd7"] };
  for (const view of ["readme", "log", "manage"]) {
    for (const [extra, line] of [
      [{ ...present, installed_version: "1.1.0" }, "v1.1.0 · TLin-Y, rebtd7"], [{ ...present, installed_version: "" }, "v? → v1.1.0 · TLin-Y, rebtd7"],
      [{ ...present, installed_version: "1.0.1" }, "v1.0.1 → v1.1.0 · TLin-Y, rebtd7"], [{ mod_version: "1.1.0" }, "v1.1.0"], [{ mod_authors: ["TLin-Y"] }, "TLin-Y"],
    ]) assert.ok(shown(extra, view).includes(line), `${view}: ${line}`);
    assert.equal(shown(present, view).filter((line) => line === "Game folder: /games/Example").length, 1);
  }
});

test("the line under a game's name has three levels, the most important first", () => {
  const { gameTags } = harness().load("components/views/GameDetails.tsx");
  const tags = (extra) => nodes(gameTags({ ...game(false), ...extra }), "span")
    .map((part) => [part.props.children, part.props.style.color]);
  const [RED, YELLOW, GREY] = ["#ff4d4d", "#ffd84d", "#8b929a"];
  assert.equal(gameTags(game(false)), undefined);
  assert.deepEqual(
    tags({ display_tags: ["fov-fix", "read-readme"], runtime: "Proton", update_available: true, offline_only: true, manual: true }),
    [["Offline only", RED], ["Manual install", RED], ["New version", YELLOW], ["Read Readme", YELLOW], ["FOV fix", GREY], ["Proton", GREY]],
  );
  for (const [tag, label] of [
    ["back-up-save", "Back up save"], ["may-be-outdated", "May be outdated"], ["set-3840x2160", "Set 3840x2160"],
    ["proton-only", "Proton only"], ["game-v1-2-2", "Game v1.2.2"], ["launcher-1920x1080", "Launcher 1920x1080"],
  ]) assert.deepEqual(tags({ display_tags: [tag] }), [[label, YELLOW]]);
  for (const [tag, label] of [["4x3-to-16x9", "4:3 -> 16:9"], ["for-16x10", "For 16:10"], ["f9-zoom", "F9 zoom"]]) {
    assert.deepEqual(tags({ display_tags: [tag] }), [[label, GREY]]);
  }
});

test("Offline Apply requires confirmation; cancellation performs no file operations", async () => {
  for (const confirm of [false, true]) {
    const h = harness({
      supported_games: [game(true)], warnings: [],
      steam_scan: { apps_scanned: 1, libraries_scanned: 1 }, catalogued_mods: 1,
    });

    const toggle = nodes(h.render(), "ToggleField")[0];
    toggle.props.onChange(true);
    assert.equal(h.calls.length, 0);
    assert.equal(h.modal.node.props.strTitle, "Offline play only");
    h.modal.node.props[confirm ? "onOK" : "onCancel"]();
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(h.calls.length, confirm ? 1 : 0);
  }
});

test("Other games apply without an Offline prompt; Offline games remove without that prompt", async () => {
  for (const [offline, applied] of [[false, true], [true, false]]) {
    const h = harness({
      supported_games: [game(offline)], warnings: [],
      steam_scan: { apps_scanned: 1, libraries_scanned: 1 }, catalogued_mods: 1,
    });
    nodes(h.render(), "ToggleField")[0].props.onChange(applied);
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(h.modal, undefined);
    assert.equal(h.calls.length, 1);
    assert.equal(h.calls[0][2], applied);
  }
});

test("A native build blocks Apply and Apply all but keeps Remove", () => {
  const card = (fields) => {
    const tree = harness({
      supported_games: [{ ...game(false), ...fields }],
      warnings: [], steam_scan: { apps_scanned: 1, libraries_scanned: 1 }, catalogued_mods: 1,
    }).render();
    return {
      locked: !!nodes(tree, "ToggleField")[0].props.disabled,
      alert: nodes(tree, "div").filter((node) => node.props.role === "alert").map((node) => String(node.props.children)).join(),
      batch: nodes(tree, "DialogButton").some((node) => String(node.props.children).startsWith("Apply all")),
      update: nodes(tree, "DialogButton").find((node) => node.props.children === "Update to v1.1.0"),
      remove: nodes(tree, "DialogButton").find((node) => node.props.children === "Remove partial mod files"),
    };
  };
  const native = card({ native_build: "linux" });
  assert.ok(native.locked && !native.batch);
  assert.match(native.alert, /^Native Linux build detected/);
  assert.match(card({ native_build: "macos" }).alert, /^Native macOS build detected/);
  assert.ok(!card({ native_build: "linux", file_status: "complete" }).locked);
  const old = { file_status: "partial", mod_version: "1.1.0" };
  assert.equal(card({ ...old, native_build: "linux" }).remove.props.disabled, false, "Update cannot run, so the old files can be removed");
  assert.deepEqual([card(old).remove, card(old).update.props.disabled], [undefined, false], "Update cleans up by itself");
  const unsure = card({ native_build: "unsure" });
  assert.ok(!unsure.locked && unsure.batch);
  assert.match(unsure.alert, /^Could not tell which build/);
  const windows = card({ native_build: "" });
  assert.ok(!windows.locked && windows.batch && !windows.alert);
});

test("Author downloads offer the author's page and stay off until the zip is found", () => {
  const page = "https://example.com/mod";
  let h;
  const card = (download) => {
    h = harness({
      supported_games: [{ ...game(false), source_kind: "author_download", download_page: page, ...download }],
      warnings: [], steam_scan: { apps_scanned: 1, libraries_scanned: 1 }, catalogued_mods: 1,
    });
    return h.render();
  };
  const text = (tree) => nodes(tree, "div").map((node) => String(node.props.children)).join("|");
  const missing = card({ download_file: "" });
  assert.ok(nodes(missing, "ToggleField")[0].props.disabled);
  const actions = ["Get", "Choose zip", "Edit", "Readme"];
  const buttons = (tree) => nodes(tree, "DialogButton").map((node) => node.props.children).filter((name) => actions.includes(name));
  assert.deepEqual(buttons(missing), ["Get", "Choose zip"]);
  nodes(missing, "DialogButton").find((node) => node.props.children === "Get").props.onClick();
  assert.equal(h.modal.node.props.strOKButtonText, "Open page");
  assert.match(h.modal.node.props.strDescription, /no message when the download finishes/);
  assert.ok(text(missing).includes("Not hosted here."));
  const found = card({ download_file: "C:\\Users\\me\\Downloads\\mod v2.zip" });
  assert.ok(!nodes(found, "ToggleField")[0].props.disabled);
  assert.deepEqual(buttons(found), ["Edit", "Readme"]);
  assert.ok(text(found).includes("Zip: mod v2.zip"), text(found));
  assert.ok(text(card({ download_file: "/x/mod.zip" })).includes("Zip: mod.zip"));
});
