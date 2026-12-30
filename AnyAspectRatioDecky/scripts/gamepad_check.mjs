// Walks the plugin's panel on a device with D-pad events and fails on what unit tests cannot see: Steam's real layout.
// It opens tabs, text pages and dialogs and moves the focus. It changes nothing. How the pages look: look_check.mjs.
//   ssh -N -L 18080:127.0.0.1:8080 deck@<address>
//   node scripts/gamepad_check.mjs 18080 [tabs|text]
import { connect as connectTo, connectSteam, literal, openPlugin, wait } from "./steam_page.mjs";

const port = Number(process.argv[2] ?? 18080);
const part = process.argv[3];
const MAX_PRESSES = 400;
const MAX_ROWS = 20;
const CANCEL = 2, L1 = 5, R1 = 6, L2 = 7, R2 = 8, UP = 9, DOWN = 10, LEFT = 11, RIGHT = 12;
const connect = (title) => connectTo(port, title);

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
      // Decky's Back button above the tabs belongs to no row, though the tabs scroll up beside it.
      const own = !(node.compareDocumentPosition(tabs()[0]) & Node.DOCUMENT_POSITION_FOLLOWING);
      const beside = own && [...root.querySelectorAll("button, [tabindex]")].some((other) => {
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

const steam = await connectSteam(port);
const dialogs = await connect("Steam Big Picture Mode");
const textBox = `[...document.querySelectorAll("div")].find((node) => /vh$/.test(node.style.maxHeight) && node.style.overflowY === "auto")`;
for (let tries = 0; tries < 3 && await dialogs(`!!${textBox}`); tries++) { // Left open by an interrupted run.
  await steam(`FocusNavController.DispatchVirtualButtonClick(${CANCEL})`);
  await wait(800);
}
await openPlugin(steam);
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
  await press(DOWN); // Steam goes back to the last item used in a list: start from its top, or the walk skips the rest.
  await press(DOWN);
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
  const cards = await page(`[...aarCheck.panel().querySelectorAll(".aar-section")].filter((card) => card.checkVisibility()).length`);
  if (stops < cards) report(`only ${stops} stops for ${cards} games`);
  if (!tabBar) report("the D-pad does not reach the tabs");
  console.log(`${name}: ${stops} stops, ${rows} rows with several controls tried`);
}

const openTab = () => page(`aarCheck.tabs().find((tab) => tab.getAttribute("aria-pressed") === "true").textContent`);
const scrolled = () => page("Math.round(aarCheck.panel().scrollTop)");
/** L2 and R2 scroll a page at a time, with the focus on it. */
const checkTriggers = async (label) => {
  if (await page("aarCheck.panel().scrollHeight < 1.5 * aarCheck.panel().clientHeight")) return;
  await page("aarCheck.panel().scrollTo(0, 0)");
  for (const [button, name, moves] of [[R2, "R2", (from, to) => to > from], [L2, "L2", (from, to) => to < from]]) {
    const from = await scrolled();
    await press(button);
    await wait(300);
    const to = await scrolled();
    const step = await page("0.8 * aarCheck.panel().clientHeight");
    const left = await page("aarCheck.panel().scrollHeight - aarCheck.panel().clientHeight") - from;
    if (name === "R2" && to - from < Math.min(step, left) - 2) problems.add(`${label}: R2 moves only ${to - from}px`);
    if (!moves(from, to)) problems.add(`${label}: ${name} does not scroll (${from} to ${to}px)`);
    if (!(await state()).inside) problems.add(`${label}: ${name} loses the focus`);
    await wait(400);
    if (await scrolled() !== to) problems.add(`${label}: the page keeps scrolling after ${name}`);
    if (name === "R2") {
      await press(DOWN);
      await wait(400);
      if (await scrolled() < to - 100) problems.add(`${label}: DOWN after R2 jumps back from ${to} to ${await scrolled()}px`);
    }
  }
};
if (part !== "text") {
  await page("aarCheck.tabs()[0].click()");
  await enter();
  for (const [button, name, tabs] of [[R1, "R1", ["Mods", "Settings", "Games"]], [L1, "L1", ["Settings", "Mods", "Games"]]]) {
    for (const expected of tabs) {
      const { tab } = await press(button);
      await wait(700);
      if (await openTab() !== expected || tab !== ["Games", "Mods", "Settings"].indexOf(expected)) problems.add(`${name} does not go to ${expected}`);
      if (name === "R1") await checkTriggers(expected);
    }
  }
  console.log("L1, R1, L2 and R2 tried on every tab");
}

const buttons = `[...document.querySelectorAll("button")].filter((button) => button.checkVisibility())`;
const click = async (view, label) => {
  const found = await view(`(() => {
    const button = ${buttons}.find((item) => item.textContent.trim().startsWith(${literal(label)}));
    button?.focus();
    button?.click();
    return !!button;
  })()`);
  await wait(1500);
  return found;
};
// Presses DOWN to the end of a text, or `limit` times in a long one: every step must leave part of the previous screen visible.
const readThrough = async (label, view, box, limit = MAX_PRESSES) => {
  // The end is where the last text shows in full: what Steam leaves blank below it differs between devices.
  const position = () => view(`((box) => {
    const texts = document.createTreeWalker(box, NodeFilter.SHOW_TEXT);
    let last = box;
    for (let node = texts.nextNode(); node; node = texts.nextNode()) if (node.data.trim() && node.parentElement.checkVisibility()) last = node;
    const range = document.createRange();
    range.selectNodeContents(last);
    const { scrollTop: top, clientHeight: height } = box;
    return { top, height, end: Math.max(0, Math.round(top + range.getBoundingClientRect().bottom - box.getBoundingClientRect().top - height)) };
  })(${box})`);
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
  if (before.top < before.end - 2 && (steps < limit || before.top < before.height)) problems.add(`${label}: the D-pad stops at ${Math.round(before.top)} of ${before.end}px`);
  console.log(`${label}: ${Math.round(before.top)} of ${before.end}px in ${steps} presses`);
};
// The labels are the English ones.
for (const [tab, label] of part === "tabs" ? [] : [[0, "Edit"], [0, "Readme"], [0, "Log"], [2, "How to use"], [1, "All supported games"], [1, "TLin-Y"]]) {
  await page(`aarCheck.tabs()[${tab}].click()`);
  await wait(1500);
  await enter(); // A player presses a button only with the focus in the panel.
  if (await click(page, label)) {
    if (label !== "All supported games" && !(await state()).text.startsWith("Back")) problems.add(`${label}: the page does not take the focus, so B closes the plugin`);
    await enter();
    await checkTriggers(label);
    await page("aarCheck.panel().scrollTo(0, 0)");
    await readThrough(label, page, "aarCheck.panel()", /^(All|TLin)/.test(label) ? 12 : undefined);
    if (label === "All supported games") {
      await click(page, label);
      continue;
    }
    await press(CANCEL);
    await wait(700);
    const back = await page(`aarCheck.visible() && !${buttons}.some((button) => /^Back( to games)?$/.test(button.textContent.trim()))`);
    if (!back) throw new Error(`${label}: B does not go back to the tab`);
    if (!(await state()).text.startsWith(label)) problems.add(`${label}: B does not go back to the button that opened the page`);
  } else console.log(`${label}: no such button here, skipped`);
}
/** B closes the dialog on the screen, and Steam rebuilds the panel. */
const closeDialog = async (label, open) => {
  await press(CANCEL);
  for (let tries = 0; tries < 4 && await dialogs(open); tries++) await wait(500);
  if (await dialogs(open)) throw new Error(`B does not close the ${label} dialog`);
  for (let tries = 0; tries < 20 && !await page("aarCheck.visible()"); tries++) await wait(500);
};
if (!part) {
  const settings = async (label) => {
    await page("aarCheck.tabs()[2].click()");
    await wait(1500);
    if (!await click(page, label)) throw new Error(`Button not found: ${label}`);
  };
  await settings("Choose games");
  const focus = () => dialogs(`(() => {
    const node = document.querySelector(".gpfocus");
    return node ? { y: Math.round(node.getBoundingClientRect().top), tag: node.tagName, text: node.textContent.slice(0, 30) } : null;
  })()`);
  const steps = [await focus()];
  for (let step = 0; step < 3; step++) {
    await press(DOWN);
    await wait(250);
    steps.push(await focus());
  }
  console.log(`Choose games dialog: ${steps.map((step) => step ? step.text || step.tag : "no focus").join(" > ")}`);
  if (steps.some((step, index) => !step || (index && step.y === steps[index - 1]?.y && step.text === steps[index - 1]?.text))) problems.add("Choose games dialog: DOWN does not move through the list");
  await closeDialog("Choose games", `[...document.querySelectorAll("button")].some((node) => node.checkVisibility() && node.textContent.trim() === "Close")`);

  await page("aarCheck.tabs()[2].click()");
  await wait(1000);
  await click(page, "More settings");
  await settings("View log");
  await press(UP);
  await readThrough("View log dialog", dialogs, textBox, 12);
  await closeDialog("View log", `!!${textBox}`);
}

await page("aarCheck.tabs()[0].click()");
for (const problem of problems) console.error(`FAIL ${problem}`);
console.log(problems.size ? `${problems.size} problem(s)` : "OK");
process.exit(problems.size ? 1 : 0);
