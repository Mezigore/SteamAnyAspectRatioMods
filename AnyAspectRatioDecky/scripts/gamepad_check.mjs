// Walks the plugin's panel on a device with D-pad events and fails on what unit tests cannot see: Steam's real layout.
// It opens tabs and moves the focus, nothing else.
//   ssh -N -L 18080:127.0.0.1:8080 deck@<address>
//   node scripts/gamepad_check.mjs 18080
const port = Number(process.argv[2] ?? 18080);
const MAX_PRESSES = 400;
const UP = 9, DOWN = 10, LEFT = 11, RIGHT = 12;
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
    tabs, rail,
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

const steam = await connect("SharedJSContext");
const pluginLoaded = "window.DFL && window.DeckyPluginLoader?.plugins?.some(({ name }) => name === 'AnyAspectRatio')";
for (let tries = 0; !await steam(pluginLoaded); tries++) {
  if (tries === 30) throw new Error("Decky has not loaded AnyAspectRatio.");
  await wait(1000);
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

const problems = new Set();
for (const [index, name] of (await page("aarCheck.tabs().map((tab) => tab.textContent)")).entries()) {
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
    if (!focus.beside) return;
    rows++;
    const next = await press(RIGHT);
    if (next.scrolled) report(`"${next.text}" scrolls the panel sideways`);
    if (!next.inside || next.x <= focus.x) report(`RIGHT does not move on from "${focus.text}"`);
    if (!next.inside) await enter();
    else if (!same(next, focus)) await press(LEFT);
  });
  if (!tabBar) report("the D-pad does not reach the tabs");
  console.log(`${name}: ${stops} stops, ${rows} rows with several controls`);
}
await page("aarCheck.tabs()[0].click()");
for (const problem of problems) console.error(`FAIL ${problem}`);
console.log(problems.size ? `${problems.size} problem(s)` : "OK");
process.exit(problems.size ? 1 : 0);
