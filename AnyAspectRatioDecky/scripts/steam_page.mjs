// Opens the plugin on a device and talks to Steam's pages. Tunnel first: ssh -N -L 18080:127.0.0.1:8080 deck@<address>
export const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

const UNSAFE_IN_CODE = /[<>\u2028\u2029]/g;

/** A value as code, to put into an expression for `connect`. */
export const literal = (value) =>
  JSON.stringify(value).replace(UNSAFE_IN_CODE, (sign) => `\\u${sign.charCodeAt(0).toString(16).padStart(4, "0")}`);

/** A function that runs an expression in one of Steam's pages; `.send` is the raw debugger call. */
export async function connect(port, title) {
  const targets = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
  const target = targets.find((item) => item.title.startsWith(title));
  if (!target) throw new Error(`Steam page not found: ${title}`);
  const socket = new WebSocket(`ws://127.0.0.1:${port}${new URL(target.webSocketDebuggerUrl).pathname}`);
  await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = () => reject(new Error(title)); });
  const pending = new Map();
  let id = 0;
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    const resolve = pending.get(message.id);
    pending.delete(message.id);
    if (typeof resolve === "function") resolve(message.result);
  };
  const send = (method, params) => new Promise((resolve) => {
    pending.set(++id, resolve);
    socket.send(JSON.stringify({ id, method, params }));
  });
  const run = async (expression) => {
    const result = await send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true });
    if (result?.exceptionDetails) throw new Error(result.exceptionDetails.exception?.description ?? "evaluation failed");
    return result?.result?.value;
  };
  return Object.assign(run, { send });
}

/** Steam's main page, once the plugin is loaded. */
export async function connectSteam(port) {
  if (await connect(port, "Screensaver").catch(() => null)) throw new Error("Steam's screensaver is on: press a button on the device first.");
  const steam = await connect(port, "SharedJSContext");
  const pluginLoaded = "window.DFL && window.DeckyPluginLoader?.plugins?.some(({ name }) => name === 'AnyAspectRatio')";
  for (let tries = 0; !await steam(pluginLoaded); tries++) {
    if (tries === 30) throw new Error("Decky has not loaded AnyAspectRatio.");
    await wait(1000);
  }
  return steam;
}

export const openPlugin = async (steam) => {
  await steam("DFL.Navigation.OpenQuickAccessMenu(DFL.QuickAccessTab.Decky)");
  await wait(1200);
  await steam("DeckyPluginLoader.deckyState.setActivePlugin('AnyAspectRatio')");
};
