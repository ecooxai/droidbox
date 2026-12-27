#!/bin/bash
# Compiles the input agent against stubs of the few framework classes it uses.
set -euo pipefail
. "$(dirname "$0")/env.sh"
A=$DBX_REPO/guest/agent; O=$OUT/agent
rm -rf "$O"; mkdir -p "$O/stubs" "$O/classes" "$OUT/vendor/framework"
javac --release 8 -Xlint:-options -d "$O/stubs" $(find "$A/stubs" -name '*.java')
javac --release 8 -Xlint:-options -cp "$O/stubs" -d "$O/classes" $(find "$A/src" -name '*.java')
# This dexer knows class files up to Java 7; the sources use nothing newer.
python3 - "$O/classes" <<'P'
import pathlib, sys
for f in pathlib.Path(sys.argv[1]).rglob("*.class"):
    b = bytearray(f.read_bytes()); b[7] = 51; f.write_bytes(b)
P
dalvik-exchange --dex --output="$OUT/vendor/framework/droidbox-agent.jar" "$O/classes"
echo "built vendor/framework/droidbox-agent.jar"
