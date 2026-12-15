#!/usr/bin/env bash
set -euo pipefail
# Never attach the real MainWindow harness to a user's desktop/clipboard/config.
binary=${1:?Usage: run-layout-tests.sh /absolute/path/to/guilayouttests [output-directory]}
task_tmp=$(mktemp -d /tmp/weave-layout-test.XXXXXX)
trap 'rm -rf -- "$task_tmp"' EXIT
export XDG_CONFIG_HOME="$task_tmp/config" XDG_DATA_HOME="$task_tmp/data"
export XDG_CACHE_HOME="$task_tmp/cache" XDG_RUNTIME_DIR="$task_tmp/runtime"
export TMPDIR="$task_tmp" WEAVE_ISOLATED_UI_TEST=1
mkdir -m 700 "$XDG_RUNTIME_DIR"
export HOME="$task_tmp/home"
mkdir -m 700 "$HOME" "$task_tmp/bin"
# MainWindow resolves helpers beside its executable. Never run installed cores,
# open sockets or inject input during lifecycle tests.
cp "$binary" "$task_tmp/bin/guilayouttests"
binary="$task_tmp/bin/guilayouttests"
cat > "$task_tmp/bin/weaves" <<'STUB'
#!/bin/sh
set -eu
printf '%s\n' "$*" >> "$TMPDIR/${0##*/}.launches"
case "$0" in
  */weaves) echo 'started server (IPv4), waiting for clients' ;;
  */weavec) echo 'connected to server' ;;
esac
exec head -c 1 >/dev/null
STUB
chmod 700 "$task_tmp/bin/weaves"
cp "$task_tmp/bin/weaves" "$task_tmp/bin/weavec"
export WEAVE_TEST_STUB_DIR="$task_tmp/bin"
unset QT_QPA_PLATFORM
if [[ -n ${2:-} ]]; then
    mkdir -p "$2"
    export WEAVE_LAYOUT_PREVIEW="$2"
fi
screen=${WEAVE_TEST_SCREEN:-2800x2200x24}
[[ "$screen" =~ ^[0-9]+x[0-9]+x24$ ]] || { echo "Invalid isolated screen size" >&2; exit 2; }
xvfb-run -a -s "-screen 0 $screen" "$binary"
