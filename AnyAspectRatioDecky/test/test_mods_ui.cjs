const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const ts = require("typescript");
const i18n = require("./i18n_stub.cjs");

function createHarness(offline = false) {
  const states = [];
  let stateIndex = 0;
  let effect;
  let updateCalls = 0;
  let creditCalls = 0;
  let changed = 0;
  const opened = [];
  let resolveUpdate;
  let rejectUpdate;
  const errors = [];
  const pending = new Promise((resolve, reject) => { resolveUpdate = resolve; rejectUpdate = reject; });
  const credits = { mod_count: 1, offline_mode: offline, authors: [], pack: { file_count: 0, size_bytes: 0 } };
  const hooks = {
    useState(initial) {
      const index = stateIndex++;
      if (!(index in states)) states[index] = initial;
      return [states[index], (value) => { states[index] = value; }];
    },
    useEffect(callback) { effect = callback; },
    useSyncExternalStore(subscribe, getSnapshot) { return getSnapshot(); },
  };
  const element = (type, props) => ({ type, props: props || {} });
  const compile = (file, dependencies) => {
    const source = fs.readFileSync(path.join(__dirname, file), "utf8");
    const output = ts.transpileModule(source, {
      compilerOptions: { module: ts.ModuleKind.CommonJS, jsx: ts.JsxEmit.ReactJSX },
    }).outputText;
    const module = { exports: {} };
    new Function("require", "module", "exports", output)(
      (name) => {
        if (!(name in dependencies)) throw new Error(`Unexpected dependency: ${name}`);
        return dependencies[name];
      },
      module,
      module.exports,
    );
    return module.exports;
  };
  const formatters = compile("../src/services/formatters.ts", { "../i18n": i18n });
  const api = {
    getCredits: async () => { creditCalls += 1; return credits; },
    updateDependencies: () => { updateCalls += 1; return pending; },
  };
  const components = compile("../src/components/views/ModsTab.tsx", {
    react: hooks,
    "react/jsx-runtime": { jsx: element, jsxs: element },
    "@decky/ui": {
      ...Object.fromEntries(
        ["PanelSectionRow", "showModal"]
          .map((name) => [name, name]),
      ),
      Navigation: { NavigateToExternalWeb: (url) => opened.push(url) },
    },
    "@decky/api": {},
    "../../services/callables": api,
    "../../services/modals": { showErrorModal: (...args) => errors.push(args) },
    "../../services/formatters": formatters,
    "../modals/CleanupModal": { CleanupModal: "CleanupModal" },
    "./ScrollText": { ScrollText: "ScrollText" },
    "./GameFilter": { GameFilter: "GameFilter" },
    "./SupportedGames": { ModCount: "ModCount", ModList: "ModList", supportedGames: () => [] },
    "../../services/remembered": { useRemembered: (_key, initial) => hooks.useState(initial) },
    "./ui": new Proxy({}, { get: (_, name) => name }),
    "../../services/store": compile("../src/services/store.ts", { react: hooks }),
    "../../services/manualRefresh": { useManualRefresh: () => true },
    "../../i18n": i18n,
  });
  const render = () => {
    stateIndex = 0;
    return components.ModsTab({ onDataChanged: () => { changed += 1; } });
  };
  const find = (node, predicate) => {
    if (Array.isArray(node)) {
      for (const child of node) {
        const found = find(child, predicate);
        if (found) return found;
      }
    } else if (node && typeof node === "object") {
      if (predicate(node)) return node;
      return find(node.props?.children, predicate);
    }
    return undefined;
  };
  return {
    opened,
    render, find, errors, resolveUpdate, rejectUpdate,
    get updateCalls() { return updateCalls; },
    get creditCalls() { return creditCalls; },
    get changed() { return changed; },
    async load() {
      render();
      effect();
      await new Promise((resolve) => setImmediate(resolve));
    },
  };
}

const listed = (node) => (Array.isArray(node) ? node.flatMap(listed) : node && typeof node === "object"
  ? [...(node.type === "Button" ? [node] : []), ...listed(node.props?.children)] : []);
const updateButton = (tree) => {
  const buttons = listed(tree);
  return buttons.find((button) => button.props.children === "Update catalog & mods");
};

test("import and delete stand below the authors and report there, delete marked as risky", async () => {
  const h = createHarness();
  await h.load();
  const order = JSON.stringify(h.render());
  const at = (words) => { assert.ok(order.includes(words), words); return order.indexOf(words); };
  const places = ["Update catalog & mods", "Authors", "Thank you to every author.", "Import offline mods pack", "no offline pack imported", "Delete all local files"].map(at);
  assert.deepEqual(places, [...places].sort((a, b) => a - b));
  const tone = (label) => h.find(h.render(), (n) => n.type === "Button" && String(n.props.children).startsWith(label)).props.kind;
  assert.deepEqual([tone("Import"), tone("Delete")], [undefined, "danger"]);
});

test("catalog update reports progress and refreshes the UI", async () => {
  const h = createHarness();
  let tree = h.render();
  let button = updateButton(tree);
  assert.equal(button.props.children, "Update catalog & mods");
  assert.equal(button.props.disabled, true);
  await h.load();
  tree = h.render();
  button = updateButton(tree);
  assert.equal(button.props.disabled, false);
  const operation = button.props.onClick();
  tree = h.render();
  assert.equal(updateButton(tree).props.disabled, true);
  assert.equal(h.find(tree, (n) => n.type === "Status" && !!n.props.children && n.props.level !== "info").props.children, "Checking the repository for updates...");
  h.resolveUpdate({ catalog_changed: true, mod_count: 100, local_archive_count: 3, warnings: ["Archive warning"] });
  await operation;
  tree = h.render();
  assert.match(h.find(tree, (n) => n.type === "Status" && !!n.props.children && n.props.level !== "info").props.children, /Catalog updated: 100 mod\(s\), 3 local archive\(s\)/);
  assert.match(h.find(tree, (n) => n.type === "Status" && !!n.props.children && n.props.level !== "info").props.children, /Archive warning/);
  assert.equal(h.updateCalls, 1);
  assert.equal(h.changed, 1);
  await h.load();
  assert.equal(h.creditCalls, 2);
});

test("offline mode disables catalog update", async () => {
  const h = createHarness(true);
  await h.load();
  assert.equal(updateButton(h.render()).props.disabled, true);
  assert.equal(h.updateCalls, 0);
});

test("catalog update errors are surfaced without reporting success", async () => {
  const h = createHarness();
  await h.load();
  const operation = updateButton(h.render()).props.onClick();
  h.rejectUpdate(new Error("Network unavailable"));
  await operation;
  assert.deepEqual(h.errors, [["Update failed", "Network unavailable"]]);
  assert.equal(h.changed, 0);
  assert.equal(updateButton(h.render()).props.disabled, false);
});

test("backup-target replacement confirmation explains the original-file backup", async () => {
  let modal;
  const source = fs.readFileSync(path.join(__dirname, "../src/services/modals.tsx"), "utf8");
  const output = ts.transpileModule(source, {
    compilerOptions: { module: ts.ModuleKind.CommonJS, jsx: ts.JsxEmit.ReactJSX },
  }).outputText;
  const module = { exports: {} };
  new Function("require", "module", "exports", output)(
    (name) => {
      if (name === "react/jsx-runtime") {
        const jsx = (type, props) => ({ type, props });
        return { jsx, jsxs: jsx, Fragment: "Fragment" };
      }
      if (name === "./formatters") return { HIGHLIGHT_YELLOW: "#ffd84d" };
      if (name === "@decky/ui") return {
        ConfirmModal: "ConfirmModal",
        showModal: (node) => {
          modal = node;
          return { Close() {} };
        },
      };
      if (name === "../components/modals/LaunchOptionsInfoModal") return { LaunchOptionsInfoModal: "LaunchOptionsInfoModal" };
      if (name === "../components/modals/GameChoiceModal") return { GameChoiceModal: "GameChoiceModal" };
      if (name === "./platform") return { DESKTOP_ACTIONS: null };
      if (name === "../i18n") return i18n;
      throw new Error(`Unexpected dependency: ${name}`);
    },
    module,
    module.exports,
  );
  const confirmation = module.exports.confirmFileReplacement(
    "AI: The Somnium Files",
    ["AI_TheSomniumFiles_Data/Managed/Assembly-CSharp.dll"],
    ["AI_TheSomniumFiles_Data/Managed/Assembly-CSharp.dll"],
  );
  const [gameLine, title] = modal.props.strTitle.props.children;
  assert.deepEqual(gameLine.props, { style: { color: "#ffd84d" }, children: "AI: The Somnium Files" });
  assert.equal(title, "Replace original game file?");
  assert.match(modal.props.strDescription, /requires replacing the original/);
  assert.match(modal.props.strDescription, /backed up so it can be restored/);
  assert.equal(modal.props.strOKButtonText, "Replace original file");
  modal.props.onOK();
  assert.equal(await confirmation, true);
});

test("cleanup dialog deletes cache and logs by default and keeps saved author downloads", () => {
  const source = fs.readFileSync(path.join(__dirname, "../src/components/modals/CleanupModal.tsx"), "utf8");
  const output = ts.transpileModule(source, {
    compilerOptions: { module: ts.ModuleKind.CommonJS, jsx: ts.JsxEmit.ReactJSX },
  }).outputText;
  const states = [];
  let hook = 0;
  const module = { exports: {} };
  new Function("require", "module", "exports", output)(
    (name) => {
      if (name === "react/jsx-runtime") return { jsx: (type, props) => ({ type, props }), jsxs: (type, props) => ({ type, props }) };
      if (name === "react") return {
        useState(initial) {
          const index = hook++;
          if (!(index in states)) states[index] = initial;
          return [states[index], (value) => { states[index] = typeof value === "function" ? value(states[index]) : value; }];
        },
      };
      if (name === "@decky/ui") return { ConfirmModal: "ConfirmModal", DialogCheckbox: "DialogCheckbox" };
      if (name === "../../i18n") return i18n;
      throw new Error(`Unexpected dependency: ${name}`);
    },
    module,
    module.exports,
  );
  const chosen = [];
  const render = () => {
    hook = 0;
    return module.exports.CleanupModal({ onConfirm: (choice) => chosen.push(choice) });
  };
  let modal = render();
  assert.deepEqual(modal.props.children.map((box) => box.props.checked), [true, true, false]);
  modal.props.onOK();
  assert.deepEqual(chosen.pop(), { caches: true, logs: true, downloads: false });
  for (const box of modal.props.children) box.props.onChange(false);
  modal = render();
  assert.equal(modal.props.bOKDisabled, true);
  modal.props.children[2].props.onChange(true);
  modal = render();
  assert.equal(modal.props.bOKDisabled, false);
  modal.props.onOK();
  assert.deepEqual(chosen.pop(), { caches: false, logs: false, downloads: true });
});
