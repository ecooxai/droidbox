// cdp.mjs URL|- SECONDS [JS]: opens URL in Chromium's page over adb-forwarded DevTools (port 9222), waits,
// (PRELOAD=js runs before the page and its frames), prints console errors and the value of the JS expression. "-" keeps the current page.
const [url, secs, js] = process.argv.slice(2);
const pages = await (await fetch("http://localhost:9222/json")).json();
const ws = new WebSocket(pages.find(p => p.type === "page").webSocketDebuggerUrl);
await new Promise((ok, no) => { ws.onopen = ok; ws.onerror = no; });
let id = 0; const waiting = new Map();
const send = (method, params = {}) => new Promise(ok => { waiting.set(++id, ok); ws.send(JSON.stringify({ id, method, params })); });
ws.onmessage = ({ data }) => {
  const m = JSON.parse(data);
  if (m.id) { waiting.get(m.id)(m.result ?? m.error); return; }
  if (m.method === "Runtime.exceptionThrown") console.log("exception:", m.params.exceptionDetails.exception?.description?.slice(0, 400));
  if (m.method === "Runtime.consoleAPICalled" && ["error", "warning"].includes(m.params.type))
    console.log(m.params.type + ":", m.params.args.map(a => a.value ?? a.description).join(" ").slice(0, 400));
};
await send("Runtime.enable"); await send("Page.enable");
if (process.env.PRELOAD) await send("Page.addScriptToEvaluateOnNewDocument", { source: process.env.PRELOAD });
if (url !== "-") await send("Page.navigate", { url });
await new Promise(ok => setTimeout(ok, secs * 1000));
if (js) {
  const r = await send("Runtime.evaluate", { expression: js, awaitPromise: true, returnByValue: true, userGesture: true });
  const v = r.exceptionDetails ? r.exceptionDetails.exception?.description : r.result?.value;
  // exiting cuts off what a pipe has not taken yet
  await new Promise(ok => process.stdout.write((typeof v === "string" ? v : JSON.stringify(v, null, 1)) + "\n", ok));
}
process.exit(0);
