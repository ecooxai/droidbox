#!/bin/bash
# ETC2/EAC decoding through WebGPU in Chromium, compared with Mesa's CPU decoder on random blocks.
# Needs the Mesa build (scripts/build_mesa.sh) and Chromium running with its DevTools forwarded to port 9222.
set -euo pipefail
. "$(dirname "$0")/../../scripts/env.sh"
H=$(cd "$(dirname "$0")" && pwd); M=$DBX_WORK/src/mesa; B=$OUT/mesa; A=(adb -s "${ADB_SERIAL:-127.0.0.1:5555}")
T=$(mktemp -d); trap 'kill ${P:-} 2>/dev/null || true; "${A[@]}" reverse --remove tcp:8766 2>/dev/null || true; rm -rf "$T"' EXIT
gen=$(find "$B" -name u_format_gen.h -o -name u_format_pack.h | head -1)
gcc -O1 -w -std=gnu11 -D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_STRUCT_TIMESPEC -DUTIL_ARCH_LITTLE_ENDIAN=1 \
    -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE_ENDIAN_H -ffunction-sections -fdata-sections -no-pie \
    -I"$M"/{src/mesa,src,include,src/util,src/gallium/include} -I"$B/src" -I"$(dirname "$gen")"{/..,} \
    "$H/ref.c" "$(find "$B" -name format_srgb.c | head -1)" -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
    -lm -o "$T/ref" 2>/dev/null
mkdir "$T/web"; (cd "$T/web" && ../ref); cp "$H/index.html" "$T/web/"
python3 -I -m http.server 8766 --bind 127.0.0.1 --directory "$T/web" >/dev/null 2>&1 & P=$!
"${A[@]}" reverse tcp:8766 tcp:8766 >/dev/null
R=$(node -e '(async()=>{
const v=await(await fetch("http://127.0.0.1:9222/json/version")).json(),w=new WebSocket(v.webSocketDebuggerUrl),m=new Map();let id=0;
await new Promise(r=>w.onopen=r);w.onmessage=e=>{const d=JSON.parse(e.data);m.get(d.id)?.(d.result??{})};
const s=(method,params,sessionId)=>new Promise(r=>{m.set(++id,r);w.send(JSON.stringify({id,method,params,sessionId}))});
const {targetId}=await s("Target.createTarget",{url:"http://localhost:8766/index.html"});
const {sessionId}=await s("Target.attachToTarget",{targetId,flatten:true});let t="";
for(let n=0;n<60&&!/done|EXC/.test(t);n++){await new Promise(r=>setTimeout(r,500));
t=(await s("Runtime.evaluate",{expression:"document.body?.innerText"},sessionId)).result?.value||""}
console.log(t);await s("Target.closeTarget",{targetId});process.exit()})()')
echo "$R"
[ "$(grep -c ': 0/' <<<"$R")" = 10 ]
