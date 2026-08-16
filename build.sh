#!/usr/bin/env bash
# KripOSReborn build script (Arch Linux)
set -euo pipefail
cd "$(dirname "$0")"

if ! command -v pacman >/dev/null 2>&1; then
    echo "Error: this script targets Arch Linux (pacman not found)" >&2
    exit 1
fi

PKGS=(base-devel nasm grub xorriso mtools python)
MISSING=()
for p in "${PKGS[@]}"; do
    pacman -Q "$p" >/dev/null 2>&1 || MISSING+=("$p")
done

if [ "${#MISSING[@]}" -gt 0 ]; then
    echo "Installing missing packages: ${MISSING[*]}"
    sudo pacman -S --needed --noconfirm "${MISSING[@]}"
fi

make