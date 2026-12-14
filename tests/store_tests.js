const assert = require("node:assert/strict")
const fs = require("node:fs")
const vm = require("node:vm")
const path = require("node:path")
const plugin = path.resolve(__dirname, "../plugin")
const store = {}
vm.runInNewContext(fs.readFileSync(path.join(plugin, "lib/Store.js"), "utf8")
  .replace(/^\.pragma library/, ""), store)

const env = { TITLE: "Demo App", LIST: "en,pt", EMPTY: "", VALUE: 'quoted "word" a=b\nline' }
assert.deepEqual(Array.from(store.parseEnvText(store.formatEnvMap(env))),
  Object.entries(env).map(([key, value]) => key + "=" + value))
assert.deepEqual(Array.from(store.parseEnvText("TITLE=Demo App LIST=en,pt")), ["TITLE=Demo App", "LIST=en,pt"])
for (const invalid of ["garbage", "{", '{"BAD":null}', '{"A=B":"ok"}']) {
  assert.equal(store.parseEnvText(invalid), null)
}
assert.equal(store.canPreview("https://example.org/app.AppImage?version=2"), false)
assert.equal(store.canPreview("https://github.com/a/b/releases/download/v2/demo.AppImage"), false)
assert.equal(store.canPreview("https://github.com/a/b"), true)
assert.equal(store.canPreview("/path/to/demo.AppImage"), true)
store.setStatusMeta({ total: 42, updates_available: 3 })
assert.equal(store.data.countReady, true)
assert.equal(store.data.installedCount, 42)
store.setItems(null)
store.setStatusMeta({})
assert.equal(store.data.installedCount, 42)
assert.equal(store.data.updateCount, 3)
store.setItems([])
assert.equal(store.data.installedCount, 0)
assert.equal(store.data.countReady, true)
store.setItems([
  {update_available: true}, {update_available: true, version_differs: true},
  {hidden: true, running: true, update_available: true}
])
assert.equal(store.data.updateCount, 2)
assert.equal(store.data.bulkUpdateCount, 1)
assert.equal(store.data.runningCount, 0)
assert.equal(store.data.hiddenCount, 1)
const catalog = lang => JSON.parse(fs.readFileSync(path.join(plugin, "i18n", lang + ".json")))
const en = catalog("en")
assert.deepEqual(Object.keys(en).sort(), Object.keys(catalog("pt-BR")).sort())
for (const file of fs.readdirSync(plugin).filter(f => f.endsWith(".qml"))) {
  const qml = fs.readFileSync(path.join(plugin, file), "utf8")
  for (const [, key] of qml.matchAll(/\.tn?\("([^"]+)"/g)) assert.ok(en[key], file + " missing " + key)
}
