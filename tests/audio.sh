#!/bin/bash
# Sound through Chromium on virtual PulseAudio devices: a 1 kHz tone out of Android and a 440 Hz tone into its
# microphone, both checked for gaps. Needs a droidbox started with
#   PULSE_SINK=droidbox_out PULSE_SOURCE=droidbox_mic.monitor
# Chromium open on an https page with --use-fake-ui-for-media-stream --autoplay-policy=no-user-gesture-required,
# and its DevTools forwarded to port 9222.
set -euo pipefail
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
timeout 9 parecord -d droidbox_out.monitor --file-format=wav "$T/out.wav" & R=$!
node cdp.mjs - 0 '(async()=>{const c=new AudioContext(),o=c.createOscillator(),g=c.createGain();o.frequency.value=1000;
g.gain.value=.5;o.connect(g).connect(c.destination);o.start();await new Promise(r=>setTimeout(r,6000));
const l=c.outputLatency;await c.close();return "output latency "+l*1000+" ms"})()'
wait $R || true
echo "speaker:    $(python3 tone.py "$T/out.wav" 1000)"
timeout 20 ffmpeg -v error -re -f lavfi -i "sine=440:r=48000:d=60" -f pulse -device droidbox_mic x & F=$!
sleep 1
node cdp.mjs - 0 '(async()=>{const s=await navigator.mediaDevices.getUserMedia({audio:{echoCancellation:false,
noiseSuppression:false,autoGainControl:false}}),c=new AudioContext({sampleRate:48000});
await c.audioWorklet.addModule(URL.createObjectURL(new Blob([`registerProcessor("t",class extends AudioWorkletProcessor{
process(i){if(i[0][0])this.port.postMessage(i[0][0].slice());return true}})`],{type:"text/javascript"})));
const n=new AudioWorkletNode(c,"t"),a=[],m=c.createMediaStreamSource(s);n.port.onmessage=e=>a.push(...e.data);
m.connect(n).connect(c.destination);self.keep=[c,m,n];
await new Promise(r=>setTimeout(r,8000));s.getTracks().forEach(t=>t.stop());await c.close();let t="";
for(const v of new Uint8Array(new Int16Array(a.map(v=>v*32767)).buffer))t+=String.fromCharCode(v);return btoa(t)})()' |
    python3 -c 'import base64,sys,wave
w=wave.open(sys.argv[1],"wb");w.setnchannels(1);w.setsampwidth(2);w.setframerate(48000)
w.writeframes(base64.b64decode(sys.stdin.read()))' "$T/mic.wav"
kill $F 2>/dev/null || true
echo "microphone: $(python3 tone.py "$T/mic.wav" 440)"
