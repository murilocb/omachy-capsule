#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_ID="io.github.murilocb.capsule"
GITHUB_REPO="murilocb/omachy-capsule"
BIN_DIR="${HOME}/.local/bin"
PLUGIN_DIR="${HOME}/.config/omarchy/plugins/${PLUGIN_ID}"
BUILD_DIR="${REPO_DIR}/build"

REGISTER_MIME=false
IMPORT_LEGACY=false
SYMLINK_PLUGIN=false
BINARY_ONLY=false
FROM_SOURCE=false

for arg in "$@"; do
  case "$arg" in
    --register-mime) REGISTER_MIME=true ;;
    --import-legacy) IMPORT_LEGACY=true ;;
    --dev-link) SYMLINK_PLUGIN=true ;;
    --binary-only) BINARY_ONLY=true ;;
    --from-source) FROM_SOURCE=true ;;
    -h|--help)
      cat <<EOF
Usage: ./install.sh [OPTIONS]

Install Capsule CLI (~/.local/bin/capsule) and the Omarchy shell plugin
(~/.config/omarchy/plugins/${PLUGIN_ID}).

By default on x86_64 Linux, install.sh downloads the SHA-256 verified release
binary matching manifest.json from GitHub Releases and falls back to building
locally from C++23 source (CMake + Ninja) if unavailable.

Options:
  --binary-only     Install ~/.local/bin/capsule only (used by 1-click plugin setup)
  --from-source     Skip prebuilt release download and compile locally from source
  --dev-link        Symlink plugin directory instead of copying (for local dev)
  --import-legacy   Sync ~/AppImages and import update sources from legacy apps.ini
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

PLUGIN_VERSION="$(sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "${REPO_DIR}/manifest.json" | head -n 1)"

install_prebuilt_binary() {
  local arch
  arch="$(uname -m)"
  if [ "${arch}" != "x86_64" ] || [ -z "${PLUGIN_VERSION}" ]; then
    return 1
  fi
  if ! command -v curl >/dev/null 2>&1 || ! command -v sha256sum >/dev/null 2>&1; then
    return 1
  fi

  local base_url="https://github.com/${GITHUB_REPO}/releases/download/v${PLUGIN_VERSION}"
  local tmp_dir
  tmp_dir="$(mktemp -d)"
  trap 'rm -rf "${tmp_dir}"' RETURN

  echo "[1/2] Downloading verified Capsule v${PLUGIN_VERSION} (${arch}) from GitHub Releases..."
  if ! curl --fail --silent --show-error --location --proto '=https' --tlsv1.2 \
      --max-time 60 -o "${tmp_dir}/SHA256SUMS" "${base_url}/SHA256SUMS"; then
    return 1
  fi
  if ! curl --fail --silent --show-error --location --proto '=https' --tlsv1.2 \
      --max-time 120 -o "${tmp_dir}/capsule-linux-x86_64" "${base_url}/capsule-linux-x86_64"; then
    return 1
  fi

  echo "[2/2] Verifying SHA-256 checksum and runtime compatibility..."
  if ! (cd "${tmp_dir}" && sha256sum -c SHA256SUMS >/dev/null 2>&1); then
    echo "Checksum verification failed; falling back to local build." >&2
    return 1
  fi

  chmod 0755 "${tmp_dir}/capsule-linux-x86_64"
  if ! "${tmp_dir}/capsule-linux-x86_64" --version >/dev/null 2>&1; then
    echo "Prebuilt binary incompatible with local shared libraries; falling back to local build." >&2
    return 1
  fi

  mkdir -p "${BIN_DIR}"
  install -m 0755 "${tmp_dir}/capsule-linux-x86_64" "${BIN_DIR}/capsule"
  echo "Installed prebuilt capsule v${PLUGIN_VERSION} -> ${BIN_DIR}/capsule"
  return 0
}

build_from_source() {
  echo "[1/2] Configuring & building capsule (C++23 Release)..."
  cmake -S "${REPO_DIR}" -B "${BUILD_DIR}" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "${BUILD_DIR}" --target capsule

  echo "[2/2] Installing binary to ${BIN_DIR}/capsule..."
  mkdir -p "${BIN_DIR}"
  install -m 0755 "${BUILD_DIR}/capsule" "${BIN_DIR}/capsule"
}

if [ "${FROM_SOURCE}" = true ] || ! install_prebuilt_binary; then
  build_from_source
fi

if [ "${BINARY_ONLY}" = false ]; then
  echo "Installing Omarchy plugin to ${PLUGIN_DIR}..."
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
echo "  2. Enable plugin in Omarchy Setup > Plugins (or run: omarchy bar put ${PLUGIN_ID} --section right)"
echo "  3. Try CLI: capsule sync && capsule list"
