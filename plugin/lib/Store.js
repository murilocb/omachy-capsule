.pragma library

// Shared reactive store between BarWidget.qml, Service.qml, and Panel.qml.
// Service.qml owns all long-running backend processes so closing Panel.qml never
// cancels active downloads, update checks, builds, or inotify watching.

var data = {
  items: [],
  installedCount: 0,
  hiddenCount: 0,
  runningCount: 0,
  updateCount: 0,
  appsTotalBytes: 0,
  backupsCount: 0,
  backupsTotalBytes: 0,
  lastCheckedAt: "",
  fuse2Available: true,
  bwrapAvailable: false,
  cliMissing: false,
  cliVersion: "",
  expectedVersion: "0.4.0",
  cliBuilding: false,
  checking: false,
  syncing: false,
  // Map appId -> { stage, percent, downloaded, total, usedDelta, message }
  activeJobs: {},
  settings: {
    appimages_dir: "",
    auto_check_enabled: true,
    check_interval_minutes: 360,
    move_on_integrate: true,
    keep_backup: true,
    create_symlinks: true,
    watch_folder: true,
    notify_updates: true
  },
  notice: "",
  error: "",
  revision: 0
}

var _listeners = []
var _service = null

function subscribe(fn) {
  _listeners.push(fn)
  return function() {
    var idx = _listeners.indexOf(fn)
    if (idx !== -1) _listeners.splice(idx, 1)
  }
}

function notify() {
  data.revision += 1
  for (var i = 0; i < _listeners.length; i++) {
    try {
      _listeners[i]()
    } catch (e) {}
  }
}

function registerService(svc) {
  _service = svc
  notify()
}

function unregisterService(svc) {
  if (_service === svc) _service = null
}

function service() {
  return _service
}

function setExpectedVersion(v) {
  if (v && data.expectedVersion !== v) {
    data.expectedVersion = v
    notify()
  }
}

function setCliMissing(missing) {
  if (data.cliMissing !== missing) {
    data.cliMissing = missing
    notify()
  }
}

function setCliBuilding(v) {
  if (data.cliBuilding !== !!v) {
    data.cliBuilding = !!v
    notify()
  }
}

function setItems(items) {
  var arr = Array.isArray(items) ? items : []
  data.items = arr
  data.installedCount = arr.length
  var run = 0
  var upd = 0
  var hid = 0
  for (var i = 0; i < arr.length; i++) {
    if (arr[i].running) run += 1
    if (arr[i].update_available) upd += 1
    if (arr[i].hidden) hid += 1
  }
  data.runningCount = run
  data.updateCount = upd
  data.hiddenCount = hid
  data.cliMissing = false
  notify()
}

function setStatusMeta(meta) {
  if (!meta) return
  if (typeof meta.cli_version === "string") data.cliVersion = meta.cli_version
  if (typeof meta.fuse2_available === "boolean") data.fuse2Available = meta.fuse2_available
  if (typeof meta.bwrap_available === "boolean") data.bwrapAvailable = meta.bwrap_available
  if (typeof meta.apps_total_bytes === "number") data.appsTotalBytes = meta.apps_total_bytes
  if (typeof meta.backups_count === "number") data.backupsCount = meta.backups_count
  if (typeof meta.backups_total_bytes === "number") data.backupsTotalBytes = meta.backups_total_bytes
  if (typeof meta.last_checked_at === "string") data.lastCheckedAt = meta.last_checked_at
  data.cliMissing = false
  notify()
}

function setSettings(s) {
  if (!s) return
  data.settings = s
  notify()
}

function setChecking(v) {
  data.checking = !!v
  notify()
}

function setSyncing(v) {
  data.syncing = !!v
  notify()
}

function setJobProgress(appId, jobObj) {
  var copy = {}
  for (var k in data.activeJobs) copy[k] = data.activeJobs[k]
  if (jobObj === null) {
    delete copy[appId]
  } else {
    copy[appId] = jobObj
  }
  data.activeJobs = copy
  notify()
}

function setNotice(msg) {
  data.notice = msg || ""
  if (msg) data.error = ""
  notify()
}

function setError(msg) {
  data.error = msg || ""
  if (msg) data.notice = ""
  notify()
}

function clearMessages() {
  if (data.notice !== "" || data.error !== "") {
    data.notice = ""
    data.error = ""
    notify()
  }
}

function parseEnvelope(stdout) {
  if (!stdout) return { ok: false, error: "Empty output" }
  var lines = String(stdout).trim().split(/\r?\n/)
  for (var i = lines.length - 1; i >= 0; i--) {
    var line = lines[i].trim()
    if (!line || line[0] !== "{") continue
    try {
      var obj = JSON.parse(line)
      if (typeof obj.ok === "boolean") {
        return obj
      }
    } catch (e) {}
  }
  return { ok: false, error: "Invalid JSON output" }
}

function parseDropUrls(urls) {
  if (!urls || urls.length === 0) return ""
  for (var i = 0; i < urls.length; i++) {
    var raw = String(urls[i] || "").trim()
    if (raw.indexOf("file://") === 0) {
      var decoded = decodeURIComponent(raw.slice(7))
      if (/\.appimage$/i.test(decoded)) return decoded
    } else if (/\.appimage$/i.test(raw)) {
      return raw
    }
  }
  return ""
}

function formatBytes(bytes) {
  var n = Number(bytes || 0)
  if (!isFinite(n) || n <= 0) return "0 B"
  if (n >= 1073741824) return (n / 1073741824).toFixed(1) + " GiB"
  if (n >= 1048576) return (n / 1048576).toFixed(1) + " MiB"
  if (n >= 1024) return Math.round(n / 1024) + " KiB"
  return n + " B"
}

function formatEnvMap(envObj) {
  if (!envObj || typeof envObj !== "object") return ""
  var parts = []
  for (var k in envObj) {
    if (Object.prototype.hasOwnProperty.call(envObj, k)) {
      parts.push(k + "=" + envObj[k])
    }
  }
  return parts.join(" ")
}

function parseEnvText(raw) {
  var out = []
  var tokens = String(raw || "").trim().split(/[\s,]+/)
  for (var i = 0; i < tokens.length; i++) {
    var t = tokens[i].trim()
    if (!t) continue
    var eq = t.indexOf("=")
    if (eq > 0) out.push(t)
  }
  return out
}

function dirnameOf(path) {
  var s = String(path || "")
  var idx = s.lastIndexOf("/")
  return idx > 0 ? s.slice(0, idx) : s
}

function formatRelativeTime(isoStr) {
  if (!isoStr) return ""
  var ts = Date.parse(String(isoStr))
  if (!isFinite(ts)) return ""
  var diffSec = Math.max(0, Math.floor((Date.now() - ts) / 1000))
  if (diffSec < 60) return "<1m"
  var mins = Math.floor(diffSec / 60)
  if (mins < 60) return mins + "m"
  var hrs = Math.floor(mins / 60)
  if (hrs < 48) return hrs + "h"
  return Math.floor(hrs / 24) + "d"
}

function releasePageUrl(src) {
  if (!src || typeof src !== "object") return ""
  var kind = String(src.kind || "").toLowerCase()
  var repo = String(src.repo || "").trim()
  var url = String(src.url || "").trim().replace(/\/+$/, "")
  if (kind === "github" && repo) return "https://github.com/" + repo + "/releases"
  if (kind === "gitlab" && repo) return (url || "https://gitlab.com") + "/" + repo + "/-/releases"
  if (kind === "codeberg" && repo) return "https://codeberg.org/" + repo + "/releases"
  if (kind === "forgejo" && repo && url) return url + "/" + repo + "/releases"
  if ((kind === "zsync" || kind === "static") && url) return url
  return ""
}
