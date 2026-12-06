.pragma library

// Shared reactive store between BarWidget.qml, Service.qml, and Panel.qml.
// Service.qml owns all long-running backend processes so closing Panel.qml never
// cancels active downloads, update checks, or inotify watching.

var data = {
  items: [],
  installedCount: 0,
  runningCount: 0,
  updateCount: 0,
  fuse2Available: true,
  bwrapAvailable: false,
  cliMissing: false,
  checking: false,
  syncing: false,
  // Map appId -> { stage, percent, downloaded, total, usedDelta, message }
  activeJobs: {},
  settings: {
    appimages_dir: "",
    auto_check_enabled: true,
    check_interval_minutes: 360,
    keep_backup: true,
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

function setCliMissing(missing) {
  if (data.cliMissing !== missing) {
    data.cliMissing = missing
    notify()
  }
}

function setItems(items) {
  var arr = Array.isArray(items) ? items : []
  data.items = arr
  data.installedCount = arr.length
  var run = 0
  var upd = 0
  for (var i = 0; i < arr.length; i++) {
    if (arr[i].running) run += 1
    if (arr[i].update_available) upd += 1
  }
  data.runningCount = run
  data.updateCount = upd
  data.cliMissing = false
  notify()
}

function setStatusMeta(meta) {
  if (!meta) return
  if (typeof meta.fuse2_available === "boolean") data.fuse2Available = meta.fuse2_available
  if (typeof meta.bwrap_available === "boolean") data.bwrapAvailable = meta.bwrap_available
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
  if (!isFinite(n) || n <= 0) return ""
  if (n >= 1073741824) return (n / 1073741824).toFixed(1) + " GiB"
  if (n >= 1048576) return (n / 1048576).toFixed(1) + " MiB"
  if (n >= 1024) return Math.round(n / 1024) + " KiB"
  return n + " B"
}
