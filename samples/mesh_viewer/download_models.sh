#!/usr/bin/env bash

set -euo pipefail

# Downloads glTF test models from KhronosGroup/glTF-Sample-Assets into
# resource/models/<Model>/ next to this script. Each model directory gets
# the .gltf plus every buffer and image it references, and its LICENSE.md.
#
# Usage: ./download_models.sh [-f] [MODEL...]
#   -f       re-download models that are already present
#   MODEL    model names from glTF-Sample-Assets/Models (default: see MODELS)

# Pinned so the downloaded files don't change
REV=e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea
BASE="https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/$REV/Models"

MODELS=(Box Avocado DamagedHelmet)

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="$SCRIPT_DIR/resource/models"

force=0
if [[ "${1:-}" == "-f" ]]; then
	force=1
	shift
fi
if [[ $# -gt 0 ]]; then
	MODELS=("$@")
fi

fetch() {
	curl -fsSL --retry 3 "$1" -o "$2"
}

# Prints "<uri>\t<path>" for each buffer and image a .gltf references, where
# path is the percent-decoded uri. Embedded data: URIs are skipped.
referenced_uris() {
	python3 -I -c '
import json, sys, urllib.parse
j = json.load(open(sys.argv[1]))
for e in j.get("buffers", []) + j.get("images", []):
    u = e.get("uri")
    if u and not u.startswith("data:"):
        print(u + "\t" + urllib.parse.unquote(u))
' "$1"
}

for m in "${MODELS[@]}"; do
	dst="$OUT_DIR/$m"
	if [[ $force -eq 0 && -f "$dst/$m.gltf" ]]; then
		echo "$m: already present"
		continue
	fi

	echo "$m: downloading"
	mkdir -p "$OUT_DIR"
	tmp="$(mktemp -d "$OUT_DIR/.download.XXXXXX")"
	trap 'rm -rf "$tmp"' EXIT

	fetch "$BASE/$m/glTF/$m.gltf" "$tmp/$m.gltf"
	while IFS=$'\t' read -r uri path; do
		case "$path" in
		/* | *..*) echo "$m: refusing unsafe path '$path'" >&2; exit 1 ;;
		esac
		mkdir -p "$tmp/$(dirname "$path")"
		fetch "$BASE/$m/glTF/$uri" "$tmp/$path"
	done < <(referenced_uris "$tmp/$m.gltf")
	fetch "$BASE/$m/LICENSE.md" "$tmp/LICENSE.md"

	chmod 755 "$tmp"
	rm -rf "$dst"
	mv "$tmp" "$dst"
	trap - EXIT
done
