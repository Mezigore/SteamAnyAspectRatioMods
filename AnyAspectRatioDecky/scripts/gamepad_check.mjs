// Walks the plugin's panel on a device with D-pad events and fails on what unit tests cannot see: Steam's real layout.
// It opens tabs, text pages and dialogs and moves the focus. It changes no setting and no mod.
//   ssh -N -L 18080:127.0.0.1:8080 deck@<address>
//   node scripts/gamepad_check.mjs 18080 [tabs|text]
const port = Number(process.argv[2] ?? 18080);
const part = process.argv[3];
const MAX_PRESSES = 400;
const MAX_ROWS = 20;
const BLANK_END = 60;
const CANCEL = 2, UP = 9, DOWN = 10, LEFT = 11, RIGHT = 12;
const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function connect(title) {
  const targets = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
  const target = targets.find((item) => item.title.startsWith(title));
  if (!target) throw new Error(`Steam page not found: ${title}`);
  const socket = new WebSocket(`ws://127.0.0.1:${port}${new URL(target.webSocketDebuggerUrl).pathname}`);
  await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = () => reject(new Error(title)); });
  const pending = new Map();
  let id = 0;
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    pending.get(message.id)?.(message.result);
    pending.delete(message.id);
  };
  return async (expression) => {
    const result = await new Promise((resolve) => {
      pending.set(++id, resolve);
      socket.send(JSON.stringify({ id, method: "Runtime.evaluate", params: { expression, awaitPromise: true, returnByValue: true } }));
    });
    if (result?.exceptionDetails) throw new Error(result.exceptionDetails.exception?.description ?? "evaluation failed");
    return result?.result?.value;
  };
}

function installHelpers() {
  const tabs = () => [...document.querySelectorAll("button[aria-pressed], [role=button][aria-pressed]")];
  const panel = () => {
    for (let node = tabs()[0]; node; node = node.parentElement) {
      if (/auto|scroll/.test(getComputedStyle(node).overflowY) && node.clientWidth > 200) return node;
    }
  };
  const rail = () => [...document.querySelectorAll(".Focusable")].filter((node) => {
    const box = node.getBoundingClientRect();
    return node.checkVisibility() && box.left < 5 && box.width > 30 && box.width < 70 && box.height > 30 && box.height < 90;
  });
  window.aarCheck = {
    tabs, rail, panel,
    visible: () => !!tabs()[0]?.checkVisibility(),
    state() {
      const node = document.querySelector(".gpfocus");
      const root = panel();
      if (!node || !root) return { inside: false, text: "" };
      const box = node.getBoundingClientRect();
      const beside = [...root.querySelectorAll("button, [tabindex]")].some((other) => {
        const place = other.getBoundingClientRect();
        return !other.contains(node) && !node.contains(other) && other.checkVisibility()
          && place.left >= box.right - 2 && place.top < box.bottom - 8 && place.bottom > box.top + 8;
      });
      return {
        text: (node.getAttribute("aria-label") || node.textContent).trim().slice(0, 40),
        inside: root.contains(node), tab: tabs().indexOf(node), visible: node.checkVisibility(), beside,
        x: Math.round(box.left), y: Math.round(box.top + root.scrollTop),
        scrolled: root.scrollLeft, width: root.clientWidth, content: root.scrollWidth,
      };
    },
  };
}

if (await connect("Screensaver").catch(() => null)) throw new Error("Steam's screensaver is on: press a button on the device first.");
const steam = await connect("SharedJSContext");
const pluginLoaded = "window.DFL && window.DeckyPluginLoader?.plugins?.some(({ name }) => name === 'AnyAspectRatio')";
for (let tries = 0; !await steam(pluginLoaded); tries++) {
  if (tries === 30) throw new Error("Decky has not loaded AnyAspectRatio.");
  await wait(1000);
}
const dialogs = await connect("Steam Big Picture Mode");
const textBox = `[...document.querySelectorAll("div")].find((node) => /vh$/.test(node.style.maxHeight) && node.style.overflowY === "auto")`;
for (let tries = 0; tries < 3 && await dialogs(`!!${textBox}`); tries++) { // Left open by an interrupted run.
  await steam(`FocusNavController.DispatchVirtualButtonClick(${CANCEL})`);
  await wait(800);
}
await steam("DFL.Navigation.OpenQuickAccessMenu(DFL.QuickAccessTab.Decky)");
await wait(1200);
await steam("DeckyPluginLoader.deckyState.setActivePlugin('AnyAspectRatio')");
await wait(4000);
const page = await connect("QuickAccess");
await page(`(${installHelpers})()`);
for (let index = await page("aarCheck.rail().length") - 1; index >= 0 && !await page("aarCheck.visible()"); index--) {
  await page(`aarCheck.rail()[${index}].click()`);
  await wait(900);
}
if (!await page("aarCheck.visible()")) throw new Error("The AnyAspectRatio panel did not open.");

const state = () => page("aarCheck.state()");
const press = async (button) => {
  await steam(`FocusNavController.DispatchVirtualButtonClick(${button})`);
  await wait(110);
  return state();
};
const same = (a, b) => a.text === b.text && a.x === b.x && a.y === b.y;
const enter = async () => {
  for (let tries = 0; tries < 3 && !(await state()).inside; tries++) await press(RIGHT);
};
const walk = async (button, visit) => {
  let current = await state();
  for (let presses = 0, still = 0; presses < MAX_PRESSES && still < 2 && current.inside; presses++) {
    await visit?.(current);
    const next = await press(button);
    still = same(current, next) ? still + 1 : 0;
    current = next;
  }
  return current;
};

await page(`[...document.querySelectorAll("button")].find((button) => button.textContent.trim() === "Back to games")?.click()`);
await wait(500);
const problems = new Set();
for (const [index, name] of part === "text" ? [] : (await page("aarCheck.tabs().map((tab) => tab.textContent)")).entries()) {
  const report = (problem) => problems.add(`${name}: ${problem}`);
  await page(`aarCheck.tabs()[${index}].click()`);
  await wait(2000);
  await enter();
  await walk(UP);
  let stops = 0, rows = 0, tabBar = false;
  await walk(DOWN, async (focus) => {
    stops++;
    tabBar ||= focus.tab >= 0;
    if (!focus.visible) report(`the focus is on a hidden control ("${focus.text}")`);
    if (focus.content > focus.width) report(`the content is ${focus.content}px wide in a ${focus.width}px panel`);
    if (focus.scrolled) report(`"${focus.text}" scrolls the panel sideways`);
    if (!focus.beside || rows === MAX_ROWS) return;
    rows++;
    const next = await press(RIGHT);
    if (next.scrolled) report(`"${next.text}" scrolls the panel sideways`);
    if (!next.inside || next.x <= focus.x) report(`RIGHT does not move on from "${focus.text}"`);
    if (!next.inside) await enter();
    else if (!same(next, focus)) await press(LEFT);
  });
  if (!tabBar) report("the D-pad does not reach the tabs");
  console.log(`${name}: ${stops} stops, ${rows} rows with several controls tried`);
}

const buttons = `[...document.querySelectorAll("button")].filter((button) => button.checkVisibility())`;
const click = async (view, label) => {
  const found = await view(`(() => {
    const button = ${buttons}.find((item) => item.textContent.trim().startsWith(${JSON.stringify(label)}));
    button?.click();
    return !!button;
  })()`);
  await wait(1500);
  return found;
};
// Presses DOWN to the end of a text, or `limit` times in a long one: every step must leave part of the previous screen visible.
const readThrough = async (label, view, box, limit = MAX_PRESSES) => {
  const position = () => view(`(({ scrollTop, scrollHeight, clientHeight }) =>
    ({ top: scrollTop, end: scrollHeight - clientHeight, height: clientHeight }))(${box})`);
  let before = await position();
  let steps = 0;
  for (let still = 0; still < 6 && steps < limit; steps++) {
    await press(DOWN);
    await wait(300);
    const now = await position();
    if (now.top - before.top > now.height) problems.add(`${label}: one press skips ${Math.round(now.top - before.top)}px of text`);
    still = now.top === before.top ? still + 1 : 0;
    before = now;
  }
  if (before.top < before.end - BLANK_END && (steps < limit || before.top < before.height)) problems.add(`${label}: the D-pad stops at ${Math.round(before.top)} of ${before.end}px`);
  console.log(`${label}: ${Math.round(before.top)} of ${before.end}px in ${steps} presses`);
};
// The labels are the English ones.
for (const [tab, label, back] of part === "tabs" ? [] : [[0, "ReadMe", "Back to games"], [0, "Log", "Back to games"], [1, "How to use", "Back"]]) {
  await page(`aarCheck.tabs()[${tab}].click()`);
  await wait(1500);
  if (await click(page, label)) {
    await enter();
    await readThrough(label, page, "aarCheck.panel()");
    await click(page, back);
  } else console.log(`${label}: no such button here, skipped`);
}
for (const [tab, label] of part === "tabs" ? [] : [[1, "TLin-Y"], [2, "View log"]]) {
  await page(`aarCheck.tabs()[${tab}].click()`);
  await wait(1500);
  if (!await click(page, label)) throw new Error(`Button not found: ${label}`);
  await press(UP);
  await readThrough(`${label} dialog`, dialogs, textBox, 12);
  await press(CANCEL);
  if (await dialogs(`!!${textBox}`)) await wait(700);
  if (await dialogs(`!!${textBox}`)) throw new Error(`B does not close the ${label} dialog`);
  for (let tries = 0; tries < 20 && !await page("aarCheck.visible()"); tries++) await wait(500); // Steam rebuilds the panel.
}
await page("aarCheck.tabs()[0].click()");
for (const problem of problems) console.error(`FAIL ${problem}`);
console.log(problems.size ? `${problems.size} problem(s)` : "OK");
process.exit(problems.size ? 1 : 0);
