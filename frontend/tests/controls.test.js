"use strict";

// Keyboard shortcuts press buttons from code, which a disabled button does not
// stop on its own. The run shortcut must not start a job the ui is holding
// back, during a stop or while another job runs.

const test = require("node:test");
const assert = require("node:assert");
const { loadFrontend } = require("./harness");

function withShortcuts() {
  const binds = {};
  const app = loadFrontend(["controls.js"], {
    Mousetrap: {
      bind: function (keys, fn) {
        for (const k of keys) binds[k] = fn;
      },
    },
    app_config_main: {},
  });
  app.controls_ready();
  // what the button does is not under test, only whether it is pressed
  app.dom.$("#run_btn").state.handlers = {};
  app.dom.$("#boundary_btn").state.handlers = {};
  return { app: app, binds: binds };
}

for (const key of ["ctrl+enter", "command+enter"]) {
  test(`${key} runs the job when run is live`, () => {
    const { app, binds } = withShortcuts();
    binds[key]({});
    assert.deepEqual(app.dom.triggered("#run_btn"), ["click"]);
  });

  test(`${key} does nothing while a stop disables run`, () => {
    const { app, binds } = withShortcuts();
    app.dom.$("#run_btn").addClass("disabled");
    binds[key]({});
    assert.deepEqual(app.dom.triggered("#run_btn"), []);
  });

  test(`${key} does nothing while a job holds run disabled`, () => {
    // the run button's spinner sets the disabled attribute
    const { app, binds } = withShortcuts();
    app.dom.$("#run_btn").prop("disabled", true);
    binds[key]({});
    assert.deepEqual(app.dom.triggered("#run_btn"), []);
  });
}

test("the boundary shortcut also respects a disabled button", () => {
  const { app, binds } = withShortcuts();
  app.dom.$("#boundary_btn").prop("disabled", true);
  binds["ctrl+shift+enter"]({});
  assert.deepEqual(app.dom.triggered("#boundary_btn"), []);
  app.dom.$("#boundary_btn").prop("disabled", false);
  binds["ctrl+shift+enter"]({});
  assert.deepEqual(app.dom.triggered("#boundary_btn"), ["click"]);
});
