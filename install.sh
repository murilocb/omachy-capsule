#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_ID="io.github.murilocb.capsule"
BIN_DIR="${HOME}/.local/bin"
PLUGIN_DIR="${HOME}/.config/omarchy/plugins/${PLUGIN_ID}"
BUILD_DIR="${REPO_DIR}/build"

REGISTER_MIME=false
IMPORT_LEGACY=false
SYMLINK_PLUGIN=false
BINARY_ONLY=false

for arg in "$@"; do
  case "$arg" in
    --register-mime) REGISTER_MIME=true ;;
    --import-legacy) IMPORT_LEGACY=true ;;
    --dev-link) SYMLINK_PLUGIN=true ;;
    --binary-only) BINARY_ONLY=true ;;
    -h|--help)
      cat <<EOF
Usage: ./install.sh [OPTIONS]

Build and install Capsule CLI (~/.local/bin/capsule) in C++23 + CMake and the
Omarchy shell plugin (~/.config/omarchy/plugins/${PLUGIN_ID}).

Options:
  --binary-only     Build and install ~/.local/bin/capsule only (used by 1-click plugin setup)
  --dev-link        Symlink plugin directory instead of copying (for local dev)
  --import-legacy   Sync ~/AppImages and import update sources from legacy glasschan apps.ini
  --register-mime   Register Capsule as default desktop handler for .AppImage files
EOF
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 1
      ;;
  esac
done

echo "[1/3] Configuring & building capsule (C++23 Release)..."
cmake -S "${REPO_DIR}" -B "${BUILD_DIR}" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_DIR}" --target capsule

echo "[2/3] Installing binary to ${BIN_DIR}/capsule..."
mkdir -p "${BIN_DIR}"
install -m 0755 "${BUILD_DIR}/capsule" "${BIN_DIR}/capsule"

if [ "${BINARY_ONLY}" = false ]; then
  echo "[3/3] Installing Omarchy plugin to ${PLUGIN_DIR}..."
  mkdir -p "$(dirname "${PLUGIN_DIR}")"
  if [ "$(realpath -m "${REPO_DIR}")" != "$(realpath -m "${PLUGIN_DIR}")" ]; then
    rm -rf "${PLUGIN_DIR}"
    if [ "${SYMLINK_PLUGIN}" = true ]; then
      ln -s "${REPO_DIR}" "${PLUGIN_DIR}"
    else
      mkdir -p "${PLUGIN_DIR}"
      cp "${REPO_DIR}/manifest.json" "${PLUGIN_DIR}/manifest.json"
      cp -r "${REPO_DIR}/plugin" "${PLUGIN_DIR}/plugin"
    fi
  fi
fi

if [ "${IMPORT_LEGACY}" = true ]; then
  echo "Syncing AppImages and importing legacy update sources..."
  "${BIN_DIR}/capsule" sync --import-legacy
fi

if [ "${REGISTER_MIME}" = true ]; then
  echo "Registering MIME handler..."
  "${BIN_DIR}/capsule" register-mime
fi

echo
echo "Done! Next steps:"
echo "  1. Validate plugin: omarchy plugin validate \"${PLUGIN_DIR}\""
echo "  2. Enable plugin in Omarchy Setup > Plugins (or add \"${PLUGIN_ID}\" to ~/.config/omarchy/shell.json)"
echo "  3. Try CLI: capsule sync && capsule list"
