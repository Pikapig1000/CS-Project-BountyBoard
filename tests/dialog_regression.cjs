const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");

const hidden = new Set();
const dialog = {
  open: false,
  classList: {add: name => hidden.add(name), remove: name => hidden.delete(name)},
  close() { this.open = false; },
  showModal() { this.open = true; },
};
const context = vm.createContext({
  document: {addEventListener() {}, getElementById() { return dialog; }},
});
vm.runInContext(fs.readFileSync("app.js", "utf8"), context);
vm.runInContext('openModal("authModal"); closeModal("authModal"); closeModal("authModal"); openModal("authModal");', context);
assert.equal(dialog.open, true);
assert.equal(hidden.has("hidden"), false);
hidden.add("hidden");
vm.runInContext('closeModal("authModal"); openModal("authModal");', context);
assert.equal(hidden.has("hidden"), false);
console.log("PASS: dialogs reopen after repeated closes and legacy hidden state");
