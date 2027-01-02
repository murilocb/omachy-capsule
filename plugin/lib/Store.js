.pragma library

// Shared reactive store between BarWidget.qml, Service.qml, and Panel.qml.
// Service.qml owns all long-running backend processes so closing Panel.qml never
// cancels active downloads, update checks, builds, or inotify watching.

var data = {
  items: [],
  itemsRevision: 0,
  countReady: false,
  installedCount: 0,
  hiddenCount: 0,
  runningCount: 0,
  updateCount: 0,
  bulkUpdateCount: 0,
  appsTotalBytes: 0,
  backupsCount: 0,
  backupsTotalBytes: 0,
  lastCheckedAt: "",
  fuse2Available: true,
  bwrapAvailable: false,
  cliMissing: false,
  cliVersion: "",
  expectedVersion: "0.9.4",
  cliBuilding: false,
  autoBuildAttemptedFor: "",
  checking: false,
  syncing: false,
  verifySummary: null,
  // Map appId -> { stage, percent, downloaded, total, usedDelta, message }
  activeJobs: {},
  settings: {
    appimages_dir: "",
    auto_check_enabled: true,
    check_interval_minutes: 360,
    move_on_integrate: true,
    keep_backup: true,
    watch_folder: true,
    notify_updates: true,
    auto_update_verified: true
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
    } catch (e) { console.warn("Capsule store listener:", e) }
  }
}

function registerService(svc) {
  _service = svc
  notify()
}

function unregisterService(svc) {
  if (_service === svc) {
    _service = null
    notify()
  }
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

function setAutoBuildAttemptedFor(key) {
  var next = String(key || "")
  if (data.autoBuildAttemptedFor !== next) {
    data.autoBuildAttemptedFor = next
  }
}

function resetTransientState() {
  var changed = false
  if (data.cliBuilding) { data.cliBuilding = false; changed = true }
  if (data.checking) { data.checking = false; changed = true }
  if (data.syncing) { data.syncing = false; changed = true }
  if (Object.keys(data.activeJobs || {}).length > 0) { data.activeJobs = {}; changed = true }
  if (changed) notify()
}

function normalizeVersionTag(v, tagPrefix) {
  var s = String(v || "").trim()
  var pfx = String(tagPrefix || "").trim()
  if (pfx && s.toLowerCase().indexOf(pfx.toLowerCase()) === 0) {
    s = s.slice(pfx.length)
  }
  s = s.replace(/^v/i, "")
  var plusIdx = s.indexOf("+")
  if (plusIdx !== -1) s = s.slice(0, plusIdx)
  return s.toLowerCase()
}

function _cmpUint(a, b) {
  var la = a.replace(/^0+/, "")
  var lb = b.replace(/^0+/, "")
  if (la.length !== lb.length) return la.length < lb.length ? -1 : 1
  if (la === lb) return 0
  return la < lb ? -1 : 1
}

function _cmpPreIdent(a, b) {
  var numRe = /^\d+$/
  var an = numRe.test(a)
  var bn = numRe.test(b)
  if (an && bn) return _cmpUint(a, b)
  if (an !== bn) return an ? -1 : 1
  var i = 0, j = 0
  while (i < a.length && j < b.length) {
    var ad = a[i] >= "0" && a[i] <= "9"
    var bd = b[j] >= "0" && b[j] <= "9"
    if (ad && bd) {
      var is = i, js = j
      while (i < a.length && a[i] >= "0" && a[i] <= "9") i += 1
      while (j < b.length && b[j] >= "0" && b[j] <= "9") j += 1
      var c = _cmpUint(a.slice(is, i), b.slice(js, j))
      if (c !== 0) return c
    } else {
      if (a[i] !== b[j]) return a[i] < b[j] ? -1 : 1
      i += 1
      j += 1
    }
  }
  if (i === a.length && j === b.length) return 0
  return i === a.length ? -1 : 1
}

function compareVersions(a, b) {
  var sa = normalizeVersionTag(a)
  var sb = normalizeVersionTag(b)
  if (sa === sb) return 0
  var dashA = sa.indexOf("-")
  var dashB = sb.indexOf("-")
  var coreA = dashA === -1 ? sa : sa.slice(0, dashA)
  var coreB = dashB === -1 ? sb : sb.slice(0, dashB)
  var preA = dashA === -1 ? "" : sa.slice(dashA + 1)
  var preB = dashB === -1 ? "" : sb.slice(dashB + 1)
  var partsA = coreA.split(".")
  var partsB = coreB.split(".")
  var numericRe = /^\d+$/
  if (partsA.every(function(p) { return numericRe.test(p) }) &&
      partsB.every(function(p) { return numericRe.test(p) }) &&
      (dashA === -1 || preA.length > 0) &&
      (dashB === -1 || preB.length > 0)) {
    var len = Math.max(partsA.length, partsB.length)
    for (var i = 0; i < len; i++) {
      var pa = i < partsA.length ? partsA[i] : "0"
      var pb = i < partsB.length ? partsB[i] : "0"
      var cc = _cmpUint(pa, pb)
      if (cc !== 0) return cc
    }
    if (preA === preB) return 0
    if (!preA) return 1
    if (!preB) return -1
    var idA = preA.split(".")
    var idB = preB.split(".")
    var plen = Math.min(idA.length, idB.length)
    for (var k = 0; k < plen; k++) {
      var pc = _cmpPreIdent(idA[k], idB[k])
      if (pc !== 0) return pc
    }
    if (idA.length !== idB.length) return idA.length < idB.length ? -1 : 1
    return 0
  }
  return sa < sb ? -1 : 1
}

function isCliOutdated(cliVer, expectedVer) {
  var c = String(cliVer || "").trim()
  var e = String(expectedVer || "").trim()
  return c !== "" && e !== "" && compareVersions(c, e) < 0
}

function setItems(items, summary) {
  if (!Array.isArray(items)) return
  if (summary) setStatusMeta(summary, true)
  var arr = items
  data.itemsRevision += 1
  data.countReady = true
  data.items = arr
  data.installedCount = arr.length
  var run = 0
  var upd = 0
  var bulk = 0
  var hid = 0
  for (var i = 0; i < arr.length; i++) {
    if (arr[i].hidden) { hid += 1; continue }
    if (arr[i].running) run += 1
    if (arr[i].update_available) upd += 1
    if (canBulkUpdate(arr[i])) bulk += 1
  }
  data.runningCount = run
  data.updateCount = upd
  data.bulkUpdateCount = bulk
  data.hiddenCount = hid
  data.cliMissing = false
  notify()
}

function setStatusMeta(meta, deferNotify) {
  if (!meta) return
  if (Number.isInteger(meta.total) && meta.total >= 0) {
    data.installedCount = meta.total
    data.countReady = true
  }
  if (Number.isInteger(meta.updates_available) && meta.updates_available >= 0)
    data.updateCount = meta.updates_available
  if (typeof meta.cli_version === "string") data.cliVersion = meta.cli_version
  if (typeof meta.fuse2_available === "boolean") data.fuse2Available = meta.fuse2_available
  if (typeof meta.bwrap_available === "boolean") data.bwrapAvailable = meta.bwrap_available
  if (typeof meta.apps_total_bytes === "number") data.appsTotalBytes = meta.apps_total_bytes
  if (typeof meta.backups_count === "number") data.backupsCount = meta.backups_count
  if (typeof meta.backups_total_bytes === "number") data.backupsTotalBytes = meta.backups_total_bytes
  if (meta.last_checked_at !== undefined) data.lastCheckedAt = meta.last_checked_at || ""
  data.cliMissing = false
  if (!deferNotify) notify()
}

function setVerifySummary(summary) {
  data.verifySummary = summary || null
  notify()
}

function isStrongVerification(v) {
  var s = String(v || "").toLowerCase()
  return s === "sha256" || s === "sha256sums" || s === "sha512" || s === "zsync-sha1" || s === "zsync+sha256"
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
  var last = data.activeJobs[appId]
  // The panel only paints whole percentages. Skip duplicate network callbacks.
  if (last && jobObj && last.stage === jobObj.stage && last.percent === jobObj.percent &&
      last.message === jobObj.message && last.usedDelta === jobObj.usedDelta &&
      last.speedBps === jobObj.speedBps && last.etaSeconds === jobObj.etaSeconds) return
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

function clearNotice() {
  if (data.notice !== "") {
    data.notice = ""
    notify()
  }
}

function clearMessages() {
  if (data.notice !== "" || data.error !== "") {
    data.notice = ""
    data.error = ""
    notify()
  }
}

function parseEnvelope(stdout) {
  if (!stdout) return { ok: false, error: "" }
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
  return { ok: false, error: "" }
}

function parseDropUrls(urls) {
  if (!urls || urls.length === 0) return ""
  for (var i = 0; i < urls.length; i++) {
    var raw = String(urls[i] || "").trim()
    if (raw.indexOf("file://") === 0) {
      var decoded = raw.slice(7)
      try { decoded = decodeURIComponent(decoded) } catch (e) {}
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

function formatSpeed(bps) {
  var n = Number(bps || 0)
  if (!isFinite(n) || n <= 0) return ""
  if (n >= 1048576) return (n / 1048576).toFixed(1) + " MB/s"
  if (n >= 1024) return Math.round(n / 1024) + " KB/s"
  return n + " B/s"
}

function formatEta(secs) {
  var s = Number(secs)
  if (!isFinite(s) || s < 0) return ""
  s = Math.round(s)
  if (s < 60) return s + "s"
  var m = Math.floor(s / 60)
  var rem = s % 60
  if (m < 60) return m + "m " + rem + "s"
  var h = Math.floor(m / 60)
  return h + "h " + (m % 60) + "m"
}

function sortItems(items, sortMode) {
  if (!Array.isArray(items) || items.length <= 1) return items || []
  var mode = String(sortMode || "name")
  var copy = items.slice()
  copy.sort(function(a, b) {
    if (mode === "recent") {
      var ta = a.last_launched_at ? Date.parse(String(a.last_launched_at)) : 0
      var tb = b.last_launched_at ? Date.parse(String(b.last_launched_at)) : 0
      if (!isFinite(ta)) ta = 0
      if (!isFinite(tb)) tb = 0
      if (ta !== tb) return tb - ta
    } else if (mode === "most_used") {
      var ca = Number(a.launch_count || 0)
      var cb = Number(b.launch_count || 0)
      if (ca !== cb) return cb - ca
    } else if (mode === "size") {
      var sa = Number(a.size_bytes || 0)
      var sb = Number(b.size_bytes || 0)
      if (sa !== sb) return sb - sa
    } else if (mode === "updated") {
      var ua = a.updated_at ? Date.parse(String(a.updated_at)) : 0
      var ub = b.updated_at ? Date.parse(String(b.updated_at)) : 0
      if (!isFinite(ua)) ua = 0
      if (!isFinite(ub)) ub = 0
      if (ua !== ub) return ub - ua
    } else {
      var fa = a.favorite ? 1 : 0
      var fb = b.favorite ? 1 : 0
      if (fa !== fb) return fb - fa
    }
    var na = String(a.name || a.id || "").toLowerCase()
    var nb = String(b.name || b.id || "").toLowerCase()
    return na < nb ? -1 : (na > nb ? 1 : 0)
  })
  return copy
}

function canBulkUpdate(item) {
  return !item.hidden && !!item.update_available && !item.version_differs && !(item.update_source && item.update_source.pinned)
}

function canPreview(raw) {
  var input = String(raw || "").trim()
  if (!/^https?:\/\//i.test(input)) return input.length > 0
  if (/\.(appimage|zsync)(?:[?#]|$)/i.test(input)) return false
  if (/\/releases\/download(?:\/|$)/i.test(input)) return false
  if (/^https:\/\/(?:www\.)?gitlab\.com\/[\w.-]+(?:\/[\w.-]+){1,7}(?:\/-\/releases(?:\/[^/?#]+)?)?\/?(?:[?#].*)?$/i.test(input)) return true
  return /^https:\/\/(?:(?:www\.)?github\.com|codeberg\.org)\/[\w.-]+\/[\w.-]+(?:\/releases(?:\/(?:latest|tag\/[^/?#]+))?)?\/?(?:[?#].*)?$/i.test(input)
}

function formatEnvMap(envObj) {
  return envObj && Object.keys(envObj).length ? JSON.stringify(envObj) : ""
}

function formatReviewEnvLines(envObj) {
  if (!envObj || typeof envObj !== "object") return []
  if (Array.isArray(envObj)) return envObj.map(function(k) { return String(k) })
  var keys = Object.keys(envObj).sort()
  var out = []
  for (var i = 0; i < keys.length; i++) {
    out.push(keys[i] + "=" + JSON.stringify(String(envObj[keys[i]])))
  }
  return out
}

function parseEnvText(raw) {
  var input = String(raw || "").trim()
  if (!input) return []
  if (input[0] !== "{") {
    // Also accept the original KEY=VALUE syntax for simple assignments.
    var pairs = input.split(/[\s,]+(?=[A-Za-z_]\w*=)/)
    return pairs.every(function(p) { return /^[A-Za-z_]\w*=/.test(p) && p.indexOf("\0") < 0 }) ? pairs : null
  }
  var env
  try { env = JSON.parse(input) } catch (e) { return null }
  if (!env || typeof env !== "object" || Array.isArray(env)) return null
  var keys = Object.keys(env)
  var out = []
  for (var i = 0; i < keys.length; i++) {
    var key = keys[i]
    if (!/^[A-Za-z0-9_]+$/.test(key) || typeof env[key] !== "string" || env[key].indexOf("\0") >= 0) return null
    out.push(key + "=" + env[key])
  }
  return out
}

function dirnameOf(path) {
  var s = String(path || "")
  var idx = s.lastIndexOf("/")
  return idx > 0 ? s.slice(0, idx) : s
}

var MAX_TIMER_MS = 2147483647

function nextCheckDelayMs(lastCheckedAt, intervalMinutes, initialDelay, nowMs) {
  var mins = Number(intervalMinutes)
  if (!isFinite(mins) || mins <= 0) mins = 360
  mins = Math.max(5, mins)
  var intervalMs = Math.min(MAX_TIMER_MS, Math.round(mins * 60000))
  if (!initialDelay) return intervalMs
  var startupGraceMs = 2 * 60000
  if (!lastCheckedAt) return startupGraceMs
  var lastTs = Date.parse(String(lastCheckedAt))
  if (!isFinite(lastTs)) return startupGraceMs
  var now = (typeof nowMs === "number" && isFinite(nowMs)) ? nowMs : Date.now()
  var elapsed = now - lastTs
  if (elapsed < 0) return intervalMs
  if (elapsed >= intervalMs) return startupGraceMs
  return Math.min(MAX_TIMER_MS, Math.max(60000, Math.round(intervalMs - elapsed)))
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
  var pageUrl = String(src.available_page_url || "").trim()
  if (/^https:\/\//i.test(pageUrl)) return pageUrl
  var kind = String(src.kind || "").toLowerCase()
  var repo = String(src.repo || "").trim()
  var url = String(src.url || "").trim().replace(/\/+$/, "")
  var isHttps = /^https:\/\//i.test(url)
  var parts = repo ? repo.split("/") : []
  var validSegs = parts.length >= 2 && parts.every(function(s) {
    return /^[A-Za-z0-9._-]+$/.test(s) && s !== "." && s !== ".."
  })
  var safeTwoPart = validSegs && parts.length === 2
  if (kind === "github" && safeTwoPart) return "https://github.com/" + repo + "/releases"
  if (kind === "gitlab" && validSegs) return (isHttps ? url : "https://gitlab.com") + "/" + repo + "/-/releases"
  if (kind === "codeberg" && safeTwoPart) return "https://codeberg.org/" + repo + "/releases"
  if (kind === "forgejo" && safeTwoPart && isHttps) return url + "/" + repo + "/releases"
  if ((kind === "zsync" || kind === "static" || kind === "electron-yml") && isHttps) return url
  return ""
}
