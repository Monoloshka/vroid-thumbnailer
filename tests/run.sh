#!/bin/sh
# Usage: tests/run.sh ./vroid-thumbnailer [SAMPLE_DIR]
# Without SAMPLE_DIR only the error paths are checked.
set -u
BIN=$1
SAMPLES=${2:-}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fail=0

expect() {   # expect RC DESCRIPTION -- command...
    want=$1; desc=$2; shift 3
    "$@" >/dev/null 2>&1; got=$?
    if [ "$got" -eq "$want" ]; then echo "ok   $desc"; else echo "FAIL $desc (rc=$got, want $want)"; fail=1; fi
}

: > "$TMP/empty.vroid"
printf 'PK\003\004garbage' > "$TMP/junk.vroid"
printf 'glTF\002\000\000\000\020\000\000\000' > "$TMP/junk.vrm"
printf '#VRML V2.0 utf8\n' > "$TMP/scene.vrm"

expect 2 "no arguments"      -- "$BIN"
expect 2 "bad size"          -- "$BIN" -s 0 "$TMP/empty.vroid" "$TMP/o.png"
expect 1 "missing file"      -- "$BIN" "$TMP/none.vroid" "$TMP/o.png"
expect 1 "empty file"        -- "$BIN" "$TMP/empty.vroid" "$TMP/o.png"
expect 1 "broken zip"        -- "$BIN" "$TMP/junk.vroid" "$TMP/o.png"
expect 1 "broken glb"        -- "$BIN" "$TMP/junk.vrm" "$TMP/o.png"
expect 1 "VRML text file"    -- "$BIN" "$TMP/scene.vrm" "$TMP/o.png"

if [ -n "$SAMPLES" ]; then
    for f in "$SAMPLES"/*; do
        case $f in *.vroid|*.vroidcustomitem|*.vrm|*.xwear|*.xavatar) ;; *) continue ;; esac
        rm -f "$TMP/o.png"
        expect 0 "$(basename "$f")" -- "$BIN" -s 128 "$f" "$TMP/o.png"
        if [ -s "$TMP/o.png" ] && ! head -c 8 "$TMP/o.png" | od -An -tx1 | grep -q '89 50 4e 47'; then
            echo "FAIL $(basename "$f"): output is not PNG"; fail=1
        fi
        case $f in *.vrm) expect 0 "$(basename "$f") (3D)" -- "$BIN" -r -s 64 "$f" "$TMP/o.png" ;; esac
    done
fi
exit $fail
