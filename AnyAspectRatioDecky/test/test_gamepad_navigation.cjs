// Renders the whole panel and checks the rules Steam's gamepad navigation needs.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const ts = require("typescript");
const i18n = require("./i18n_stub.cjs");

const SRC = path.join(__dirname, "..", "src");
const CONTROLS = ["DialogButton", "ButtonItem", "ToggleField", "DropdownItem", "TextField"];
const WARNING = "Mod x for app 1: no catalogued executable in /run/media/deck/a-very-long-folder-name";

const game = (id, extra = {}) => ({
  mod_id: id, mod_name: id, app_name: id, steam_app_id: "1", game_path: `/games/${id}`, manual: false,
  source_kind: "archive", wine_dll_overrides: [], mod_files: ["Fix.asi"], file_status: "complete",
  files_present: ["Fix.asi"], files_missing: [], log_files: ["Fix.log"], ...extra,
});
const settings = {
  catalog_repository_url: "https://github.com/example/repo", catalog_ref: "main", catalog_path: "catalog.json",
  local_archive_dir: "", offline_mode: false, ini_resolution_width: 1280, ini_resolution_height: 800, language: "",
};
const responses = {
  get_cached_scan: {
    scanned_at: "2026-12-22T00:00:00Z",
    report: {
      steam_scan: { apps_scanned: 2, libraries_scanned: 1 }, catalogued_mods: 2, warnings: [WARNING],
      supported_games: [game("Applied"), game("Manual", { manual: true })],
    },
  },
  get_credits: {
    mod_count: 2, offline_mode: false, pack: { file_count: 0, size_bytes: 0 },
    authors: [{
      name: "Author", mod_count: 2, applied_count: 1, url: "https://github.com/author",
      mods: [{ id: "a", name: "First", applied: true }, { id: "b", name: "Second", applied: false }],
      support: ["Mods", "Ko-fi", "Patreon", "PayPal"].map((label) => ({ label, url: `https://example.com/${label}` })),
    }],
  },
  get_settings: {
    settings, defaults: settings, catalog: { origin: "bundled", mod_count: 2, fetched_at: null, warning: null },
    local_archives: { count: 0, warnings: [] }, paths: { data_dir: "", log_file: "" },
  },
  get_offline_mode: false, get_language: "", get_disk_usage: 1, refresh_catalog: {}, get_log: { path: "/log", content: "one\ntwo\nthree\nfour\nfive\nsix\nseven" },
  get_mod_readme: { title: "ReadMe", content: "ReadMe text" }, get_mod_log: { name: "Fix.log", content: "Log text", truncated: false },
  get_mod_ini: { content: "[Resolution]\r\nWidth = 1280", exists: true },
};

async function openPanel() {
  const store = new Map();
  let dialog;
  let scope;
  let effects = [];
  const slot = (initial) => {
    const key = `${scope.path}#${scope.hook++}`;
    if (!store.has(key)) store.set(key, initial());
    return key;
  };
  const react = {
    Fragment: "Fragment",
    useState(initial) {
      const key = slot(() => (typeof initial === "function" ? initial() : initial));
      return [store.get(key), (next) => store.set(key, typeof next === "function" ? next(store.get(key)) : next)];
    },
    useRef: (initial) => store.get(slot(() => ({ current: initial }))),
    useSyncExternalStore: (_subscribe, snapshot) => snapshot(),
    useEffect(effect, deps) {
      const key = slot(() => null);
      const before = store.get(key);
      if (before && deps?.every((value, index) => Object.is(value, before[index]))) return;
      store.set(key, deps ?? []);
      effects.push(effect);
    },
  };
  const element = (type, props, key) => ({ type, key, props: props || {} });
  const stubs = {
    react,
    "react/jsx-runtime": { jsx: element, jsxs: element, Fragment: "Fragment" },
    "react-markdown": { __esModule: true, default: "ReactMarkdown" },
    "@decky/ui": new Proxy({ staticClasses: {}, showModal: (node) => { dialog = node; } }, { get: (own, name) => own[name] ?? name }),
    "@decky/api": {
      callable: (name) => async () => {
        if (name === "scan_supported_games") return responses.get_cached_scan.report;
        assert.ok(name in responses, `no response for ${name}`);
        return responses[name];
      },
      definePlugin: (create) => create(),
    },
  };
  const modules = new Map();
  const load = (file) => {
    if (modules.has(file)) return modules.get(file).exports;
    const module = { exports: {} };
    modules.set(file, module);
    const code = ts.transpileModule(fs.readFileSync(file, "utf8"), {
      compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020, jsx: ts.JsxEmit.ReactJSX },
    }).outputText;
    const resolve = (name) => {
      if (name in stubs) return stubs[name];
      if (name.endsWith("/i18n")) return { onLanguageChange: () => () => {}, ...i18n };
      const base = path.resolve(path.dirname(file), name);
      return load([".tsx", ".ts"].map((ext) => base + ext).find(fs.existsSync));
    };
    new Function("require", "module", "exports", "window", "localStorage", code)(
      resolve, module, module.exports, { setTimeout, clearTimeout, setInterval: () => 0, clearInterval() {} },
      { getItem: () => null, setItem() {} },
    );
    return module.exports;
  };
  const expand = (node, at) => {
    if (Array.isArray(node)) return node.map((child, index) => expand(child, `${at}/${child?.key ?? index}`));
    if (!node || typeof node !== "object") return node;
    if (typeof node.type === "function") {
      scope = { path: `${at}/${node.type.name}`, hook: 0 };
      return expand(node.type(node.props), scope.path);
    }
    return { ...node, props: { ...node.props, children: expand(node.props.children, `${at}/${node.type}`) } };
  };
  const plugin = load(path.join(SRC, "index.tsx")).default;
  const render = async () => {
    let tree;
    for (let pass = 0; pass < 6; pass++) {
      tree = expand(plugin.content, "");
      effects.splice(0).forEach((effect) => effect());
      await new Promise((resolve) => setImmediate(resolve));
    }
    return tree;
  };
  const press = async (label) => {
    all(await render(), (node) => isControl(node) && text(node).startsWith(label))[0].props.onClick();
    return render();
  };
  return {
    press,
    dialog: () => (dialog ? expand([dialog.props.strDescription, dialog.props.children], "dialog") : null),
    async open(tab) {
      all(await render(), (node) => "aria-pressed" in node.props).find((node) => text(node) === tab).props.onClick();
      return render();
    },
  };
}

const childrenOf = (node) => [node.props.children].flat(Infinity).filter((child) => child && typeof child === "object")
  .flatMap((child) => (child.type === "Fragment" ? childrenOf(child) : [child]));
const all = (node, match) => [node].flat(Infinity).filter((item) => item && typeof item === "object")
  .flatMap((item) => [...(match(item) ? [item] : []), ...childrenOf(item).flatMap((child) => all(child, match))]);
const text = (node) => (node && typeof node === "object"
  ? [Array.isArray(node) ? node : node.props.children].flat(Infinity).map(text).join("") : typeof node === "string" ? node : "");
const isControl = (node) => CONTROLS.includes(node.type);

for (const tab of ["Games", "Mods", "Settings"]) {
  test(`${tab}: the D-pad reaches every control, and only the visible ones`, async () => {
    const tree = await (await openPanel()).open(tab);
    assert.equal(all(tree, (node) => node.props["aria-pressed"] === true).map(text).join(), tab);
    assert.ok(all(tree, isControl).length > 6, "the tab has loaded");

    assert.deepEqual(all(tree, (node) => ["button", "input", "select", "a"].includes(node.type)).map(text), [],
      "Steam's navigation skips plain HTML controls");

    const hidden = all(tree, (node) => node.props.style?.display === "none" && all(node, isControl).length > 0);
    assert.equal(hidden.length, tab === "Games" ? 0 : 1);
    assert.ok(hidden.every((node) => node.type === "Focusable" && node.props.childFocusDisabled === true),
      "Steam's navigation enters hidden controls unless childFocusDisabled is set");
    assert.equal(all(tree, (node) => node.props.childFocusDisabled === true).length, hidden.length);

    const rows = all(tree, (node) => node.props.style?.display === "flex"
      && childrenOf(node).filter((child) => all(child, isControl).length > 0).length > 1);
    assert.ok(rows.length > 0);
    for (const row of rows) {
      const label = all(row, isControl).map((node) => text(node) || node.type).join(" | ");
      assert.equal(row.type, "Focusable", `left/right leaves the row: ${label}`);
      assert.equal(row.props["flow-children"], row.props.style.flexWrap === "wrap" ? "grid" : "row", label);
      for (const button of all(row, (node) => node.type === "DialogButton")) {
        assert.notEqual(button.props.style?.minWidth, undefined, `Steam's 160px minimum overflows the row: ${label}`);
      }
    }
    for (const button of all(tree, (node) => node.type === "DialogButton")) {
      assert.ok(!Object.keys(button.props.style ?? {}).some((key) => key.startsWith("background")),
        `a background hides Steam's focus highlight: ${text(button)}`);
    }
  });
}

const LONG_TEXTS = [
  ["ReadMe", "Games", "ReadMe text"], ["Log", "Games", "Log text"], ["How to use", "Mods", "Turn on a mod"],
  ["Author", "Mods", "Second"], ["View log", "Settings", "seven"],
];
for (const [label, tab, content] of LONG_TEXTS) {
  test(`${label}: the D-pad scrolls the text step by step`, async () => {
    const panel = await openPanel();
    await panel.open(tab);
    const page = [await panel.press(label), panel.dialog()];
    const [scroller, ...others] = all(page, (node) => node.props.focusable === true);
    assert.equal(others.length, 0);
    assert.ok(text(scroller).includes(content), "the text itself takes the focus");

    const moves = [];
    const place = (top, height) => ({ getBoundingClientRect: () => ({ top, bottom: top + height }) });
    const box = { ...place(0, 400), scrollHeight: 1000, clientHeight: 400, scrollBy: ({ top }) => moves.push(top) };
    globalThis.getComputedStyle = () => ({ overflowY: "auto" });
    const show = (top) => { scroller.props.ref.current = { ...place(top, 1000), parentElement: box, offsetHeight: 1000 }; };
    show(0);
    assert.deepEqual([scroller.props.onMoveUp(), scroller.props.onMoveDown()], [false, true]);
    show(-500);
    assert.deepEqual([scroller.props.onMoveUp(), scroller.props.onMoveDown()], [true, true]);
    show(-600);
    assert.equal(scroller.props.onMoveDown(), false, "at the end the focus may move on");
    assert.deepEqual(moves, [200, -200, 100]);

    scroller.props.ref.current = { ...place(-500, 0), parentElement: box, offsetHeight: 0 };
    assert.deepEqual([scroller.props.onMoveUp(), scroller.props.onMoveDown()], [false, false], "a hidden text keeps the focus");
  });
}

test("a long path in a scan warning wraps instead of widening the panel", async () => {
  const [warning] = all(await (await openPanel()).open("Games"), (node) => node.type === "div" && text(node) === WARNING);
  assert.equal(warning.props.style?.overflowWrap, "anywhere");
});

test("no view uses a plain button or a layout Steam does not have", () => {
  for (const name of fs.readdirSync(SRC, { recursive: true }).filter((file) => file.endsWith(".tsx"))) {
    const source = fs.readFileSync(path.join(SRC, name), "utf8");
    assert.ok(!/<button\b/.test(source), `${name}: plain <button>`);
    for (const [, layout] of source.matchAll(/flow-children="([^"]*)"/g)) {
      assert.ok(["row", "column", "grid"].includes(layout), `${name}: Steam has no "${layout}" layout`);
    }
  }
});
