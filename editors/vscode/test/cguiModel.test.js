'use strict';

const test = require('node:test');
const assert = require('node:assert');
const model = require('../src/cguiModel');

const SAMPLE = JSON.stringify({
  form_version: 1,
  name: 'hello',
  title: 'Hello',
  width: 420,
  height: 220,
  custom_top: { keep: true },
  controls: [
    { id: 'label_name', type: 'label', text: 'Your name:', x: 16, y: 20, width: 100, height: 24, extra: 'keep-me' },
    { id: 'button_go', type: 'button', text: 'Go', x: 120, y: 60, width: 110, height: 30, on_click: 'on_go' },
  ],
}, null, 2) + '\n';

test('parseForm accepts a valid form and rejects broken ones', () => {
  const ok = model.parseForm(SAMPLE);
  assert.equal(ok.ok, true);
  assert.equal(ok.form.controls.length, 2);
  const bad = model.parseForm('{ not json');
  assert.equal(bad.ok, false);
  const notObject = model.parseForm('[]');
  assert.equal(notObject.ok, false);
  const noControls = model.parseForm('{"form_version":1}');
  assert.equal(noControls.ok, false);
  const wrongVersion = model.parseForm('{"form_version":2,"controls":[]}');
  assert.equal(wrongVersion.ok, false);
});

test('editing preserves unknown fields and round-trips', () => {
  const parsed = model.parseForm(SAMPLE);
  const moved = model.moveControl(parsed.form, 'button_go', 10, 12, 8);
  assert.equal(moved.x, 128); // snap(120 + 10, 8)
  assert.equal(moved.y, 72);  // snap(60 + 12, 8)
  const text = model.serializeForm(parsed.form);
  const again = model.parseForm(text);
  assert.equal(again.ok, true);
  assert.deepEqual(again.form.custom_top, { keep: true });
  assert.equal(again.form.controls[0].extra, 'keep-me');
  assert.equal(again.form.controls[1].on_click, 'on_go');
});

test('addControl picks unique ids and defaults', () => {
  const form = model.parseForm(SAMPLE).form;
  const a = model.addControl(form, 'label');
  assert.ok(a.id.startsWith('ctrl_label'));
  const b = model.addControl(form, 'label');
  assert.notEqual(a.id, b.id);
  const c = model.addControl(form, 'checkbox');
  assert.equal(c.type, 'checkbox');
  assert.equal(form.controls.length, 5);
  const unknown = model.addControl(form, 'slider');
  assert.equal(unknown.type, 'label');
});

test('removeControl removes only the requested control', () => {
  const form = model.parseForm(SAMPLE).form;
  assert.equal(model.removeControl(form, 'nope'), false);
  assert.equal(model.removeControl(form, 'button_go'), true);
  assert.deepEqual(form.controls.map((c) => c.id), ['label_name']);
});

test('updateControl validates ids and keeps geometry sane', () => {
  const form = model.parseForm(SAMPLE).form;
  const ok = model.updateControl(form, 'button_go', { text: 'Click', width: 0, x: -5, on_click: 'handler' });
  assert.equal(ok.ok, true);
  assert.equal(ok.control.text, 'Click');
  assert.equal(ok.control.width, 1);
  assert.equal(ok.control.x, 0);
  assert.equal(ok.control.on_click, 'handler');

  const cleared = model.updateControl(form, 'button_go', { on_click: '' });
  assert.equal(cleared.ok, true);
  assert.equal('on_click' in cleared.control, false);

  const clash = model.updateControl(form, 'button_go', { id: 'label_name' });
  assert.equal(clash.ok, false);
  const badId = model.updateControl(form, 'button_go', { id: '1nope' });
  assert.equal(badId.ok, false);
  const badType = model.updateControl(form, 'button_go', { type: 'slider' });
  assert.equal(badType.ok, false);
});

test('hitTest returns the topmost control and snapValue rounds to the grid', () => {
  const form = model.parseForm(SAMPLE).form;
  assert.equal(model.hitTest(form, 20, 25).id, 'label_name');
  assert.equal(model.hitTest(form, 200, 75).id, 'button_go');
  assert.equal(model.hitTest(form, 400, 200), null);
  assert.equal(model.snapValue(11, 8), 8);
  assert.equal(model.snapValue(13, 8), 16);
  assert.equal(model.snapValue(13.4, 1), 13);
});
