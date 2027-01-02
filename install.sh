#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_ID="io.github.murilocb.capsule"
BIN_DIR="${HOME}/.local/bin"
PLUGIN_DIR="${XDG_CONFIG_HOME:-${HOME}/.config}/omarchy/plugins/${PLUGIN_ID}"
CACHE_ROOT="${XDG_CACHE_HOME:-${HOME}/.cache}/capsule"
PLUGINS_ROOT="$(realpath -m "${XDG_CONFIG_HOME:-${HOME}/.config}/omarchy/plugins")"
REAL_REPO_DIR="$(realpath -m "${REPO_DIR}")"
BUILD_DIR=""

SYMLINK_PLUGIN=false
BINARY_ONLY=false
UNINSTALL=false

_BIN_STAGE=""
_PLUGIN_STAGE=""
_PLUGIN_BACKUP_ROOT=""
_PLUGIN_HAD_EXISTING=false
_PLUGIN_INSTALL_VERIFIED=false

cleanup_on_exit() {
  if [ -n "${_BIN_STAGE}" ] && [ -e "${_BIN_STAGE}" ]; then
    rm -f "${_BIN_STAGE}" || true
  fi

  if [ -n "${_PLUGIN_STAGE}" ] && [ -e "${_PLUGIN_STAGE}" ]; then
    rm -rf "${_PLUGIN_STAGE}" || true
  fi

  if [ -n "${_PLUGIN_BACKUP_ROOT}" ] && [ -d "${_PLUGIN_BACKUP_ROOT}" ]; then
    if [ "${_PLUGIN_INSTALL_VERIFIED}" = true ]; then
      rm -rf "${_PLUGIN_BACKUP_ROOT}" || true
    elif [ "${_PLUGIN_HAD_EXISTING}" = true ] && { [ -e "${_PLUGIN_BACKUP_ROOT}/prev" ] || [ -L "${_PLUGIN_BACKUP_ROOT}/prev" ]; }; then
      if [ ! -e "${PLUGIN_DIR}" ] && [ ! -L "${PLUGIN_DIR}" ] && \
         mv -T --update=none-fail "${_PLUGIN_BACKUP_ROOT}/prev" "${PLUGIN_DIR}" 2>/dev/null; then
        rmdir "${_PLUGIN_BACKUP_ROOT}" 2>/dev/null || true
      else
        echo "Warning: plugin install failed and ${PLUGIN_DIR} could not be restored automatically." >&2
        echo "Your previous plugin backup is preserved at: ${_PLUGIN_BACKUP_ROOT}/prev" >&2
      fi
    else
      rmdir "${_PLUGIN_BACKUP_ROOT}" 2>/dev/null || true
    fi
  fi
}
trap cleanup_on_exit EXIT

for arg in "$@"; do
  case "$arg" in
    --dev-link) SYMLINK_PLUGIN=true ;;
    --binary-only) BINARY_ONLY=true ;;
    --uninstall) UNINSTALL=true ;;
    -h|--help)
      cat <<EOF
Usage: ./install.sh [OPTIONS]

Build and install the Capsule backend helper (~/.local/bin/capsule) from the
local C++23 source checkout (CMake + Ninja) and install the Omarchy shell
plugin (~/.config/omarchy/plugins/${PLUGIN_ID}).

Options:
  --binary-only     Build and install ~/.local/bin/capsule only (used by 1-click plugin setup)
  --dev-link        Symlink plugin directory instead of copying (for local dev)
  --uninstall       Remove Capsule backend helper and Omarchy plugin
EOF
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 1
      ;;
  esac
done

require_cmd() {
  if ! command -v "$1" >/dev/null 2>&1; then
    echo "Missing required build tool: $1 (please install cmake, ninja, gcc, and pkgconf)" >&2
    exit 1
  fi
}

build_from_source() {
  require_cmd cmake
  require_cmd ninja

  if [ -n "${CAPSULE_BUILD_DIR:-}" ]; then
    BUILD_DIR="${CAPSULE_BUILD_DIR}"
  elif [ "${BINARY_ONLY}" = true ] || \
       [ "${REAL_REPO_DIR}" = "$(realpath -m "${PLUGIN_DIR}")" ] || \
       [[ "${REAL_REPO_DIR}" == "${PLUGINS_ROOT}/"* ]]; then
    BUILD_DIR="${CACHE_ROOT}/build"
  else
    BUILD_DIR="${REPO_DIR}/build"
  fi

  if [ "${BUILD_DIR}" = "${CACHE_ROOT}/build" ]; then
    mkdir -p "${CACHE_ROOT}"
    chmod 700 "${CACHE_ROOT}" 2>/dev/null || true
    if command -v flock >/dev/null 2>&1; then
      exec 9>"${CACHE_ROOT}/build.lock"
      flock 9
    fi
    if [ -L "${BUILD_DIR}" ]; then
      echo "Error: refusing to build into symlink ${BUILD_DIR}" >&2
      exit 1
    fi
    if [ -f "${BUILD_DIR}/CMakeCache.txt" ]; then
      local cached_src
      cached_src="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "${BUILD_DIR}/CMakeCache.txt" | head -n 1)"
      if [ ! -f "${BUILD_DIR}/build.ninja" ] || \
         { [ -n "${cached_src}" ] && [ "$(realpath -m "${cached_src}")" != "${REAL_REPO_DIR}" ]; }; then
        rm -rf "${BUILD_DIR}"
      fi
    fi
  fi

  echo "[1/2] Configuring & building capsule (C++23 Release) from local checkout..."
  cmake -S "${REPO_DIR}" -B "${BUILD_DIR}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCAPSULE_BUILD_TESTS=OFF
  cmake --build "${BUILD_DIR}" --target capsule

  echo "[2/2] Installing binary atomically to ${BIN_DIR}/capsule..."
  mkdir -p "${BIN_DIR}"
  _BIN_STAGE="$(mktemp "${BIN_DIR}/.capsule-bin-XXXXXX")"
  install -m 0755 "${BUILD_DIR}/capsule" "${_BIN_STAGE}"
  mv -f "${_BIN_STAGE}" "${BIN_DIR}/capsule"
  _BIN_STAGE=""
}

install_plugin_dir() {
  local plugins_parent
  plugins_parent="$(dirname "${PLUGIN_DIR}")"
  mkdir -p "${plugins_parent}"

  if [ "$(realpath -m "${REPO_DIR}")" = "$(realpath -m "${PLUGIN_DIR}")" ]; then
    return 0
  fi

  echo "Installing Omarchy plugin to ${PLUGIN_DIR}..."

  # Stage the full copy before touching any existing installation.
  if [ "${SYMLINK_PLUGIN}" = true ]; then
    if [ ! -f "${REPO_DIR}/manifest.json" ] || [ ! -d "${REPO_DIR}/plugin" ]; then
      echo "Error: plugin files missing in ${REPO_DIR}" >&2
      return 1
    fi
  else
    _PLUGIN_STAGE="$(mktemp -d "${plugins_parent}/.capsule-stage-XXXXXX")"
    cp "${REPO_DIR}/manifest.json" "${_PLUGIN_STAGE}/manifest.json"
    cp "${REPO_DIR}/LICENSE" "${_PLUGIN_STAGE}/LICENSE"
    cp "${REPO_DIR}/install.sh" "${_PLUGIN_STAGE}/install.sh"
    cp "${REPO_DIR}/CMakeLists.txt" "${_PLUGIN_STAGE}/CMakeLists.txt"
    cp -r "${REPO_DIR}/plugin" "${_PLUGIN_STAGE}/plugin"
    cp -r "${REPO_DIR}/src" "${_PLUGIN_STAGE}/src"
    if [ ! -f "${_PLUGIN_STAGE}/manifest.json" ] || [ ! -d "${_PLUGIN_STAGE}/plugin" ]; then
      echo "Error: staged plugin verification failed" >&2
      return 1
    fi
  fi

  # Back up any existing installation using collision-refusing move before replacing it.
  if [ -e "${PLUGIN_DIR}" ] || [ -L "${PLUGIN_DIR}" ]; then
    _PLUGIN_HAD_EXISTING=true
    _PLUGIN_BACKUP_ROOT="$(mktemp -d "${plugins_parent}/.capsule-backup-XXXXXX")"
    mv -T --update=none-fail "${PLUGIN_DIR}" "${_PLUGIN_BACKUP_ROOT}/prev"
  fi

  # Place the new installation without clobbering any concurrent collision.
  if [ "${SYMLINK_PLUGIN}" = true ]; then
    ln -s -T "${REPO_DIR}" "${PLUGIN_DIR}"
    if [ ! -L "${PLUGIN_DIR}" ] || [ ! -f "${PLUGIN_DIR}/manifest.json" ] || [ ! -d "${PLUGIN_DIR}/plugin" ]; then
      rm -f "${PLUGIN_DIR}"
      echo "Error: symlink verification failed at ${PLUGIN_DIR}" >&2
      return 1
    fi
  else
    mv -T --update=none-fail "${_PLUGIN_STAGE}" "${PLUGIN_DIR}"
    _PLUGIN_STAGE=""
    if [ ! -f "${PLUGIN_DIR}/manifest.json" ] || [ ! -d "${PLUGIN_DIR}/plugin" ]; then
      echo "Error: installed plugin verification failed at ${PLUGIN_DIR}" >&2
      return 1
    fi
  fi

  _PLUGIN_INSTALL_VERIFIED=true

  # Replacement verified; remove temporary backup.
  if [ -n "${_PLUGIN_BACKUP_ROOT}" ] && [ -d "${_PLUGIN_BACKUP_ROOT}" ]; then
    rm -rf "${_PLUGIN_BACKUP_ROOT}"
    _PLUGIN_BACKUP_ROOT=""
  fi
}

run_uninstall() {
  local data_home="${XDG_DATA_HOME:-${HOME}/.local/share}"
  local cfg_home="${XDG_CONFIG_HOME:-${HOME}/.config}"
  if command -v systemctl >/dev/null 2>&1; then
    systemctl --user disable --now capsule-check.timer capsule-watch.service >/dev/null 2>&1 || true
  fi
  rm -f "${BIN_DIR}/capsule"
  rm -f "${cfg_home}/systemd/user/capsule-check.timer" \
        "${cfg_home}/systemd/user/capsule-check.service" \
        "${cfg_home}/systemd/user/capsule-watch.service"
  rm -f "${data_home}/applications/capsule-handler.desktop"
  rm -f "${data_home}/bash-completion/completions/capsule"
  rm -f "${data_home}/zsh/site-functions/_capsule"
  rm -f "${cfg_home}/fish/completions/capsule.fish"
  if [ -e "${PLUGIN_DIR}" ] || [ -L "${PLUGIN_DIR}" ]; then
    rm -rf "${PLUGIN_DIR}"
  fi
  if [ -d "${CACHE_ROOT}" ] && [ ! -L "${CACHE_ROOT}" ]; then
    rm -rf "${CACHE_ROOT}"
  fi
  if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "${data_home}/applications" >/dev/null 2>&1 || true
  fi
  echo "Capsule uninstalled (backend helper and plugin)."
  echo "Your AppImages and state directory (~/.local/state/capsule, ~/.config/capsule) were preserved."
}

if [ "${UNINSTALL}" = true ]; then
  run_uninstall
  exit 0
fi

build_from_source

if [ "${BINARY_ONLY}" = false ]; then
  install_plugin_dir
fi

echo
echo "Done! Next steps:"
echo "  1. Validate plugin: omarchy plugin validate \"${PLUGIN_DIR}\""
echo "  2. Enable plugin in Omarchy Setup > Plugins (or run: omarchy bar put ${PLUGIN_ID} --section right)"
