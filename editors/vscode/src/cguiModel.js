'use strict';

/* Pure model for the .cgui form designer. No vscode imports so `node --test`
 * can exercise it directly. Unknown fields on the form or on controls are
 * preserved: the model edits the parsed object in place and serializes it back. */

const CONTROL_TYPES = ['label', 'button', 'textbox', 'checkbox'];

const DEFAULT_SIZE = {
  label: { width: 120, height: 24 },
  button: { width: 100, height: 30 },
  textbox: { width: 160, height: 26 },
  checkbox: { width: 110, height: 24 },
};

function parseForm(text) {
  let doc;
  try {
    doc = JSON.parse(text);
  } catch (err) {
    return { ok: false, error: String(err && err.message ? err.message : err) };
  }
  if (!doc || typeof doc !== 'object' || Array.isArray(doc)) {
    return { ok: false, error: 'form root must be a JSON object' };
  }
  if (!Array.isArray(doc.controls)) {
    return { ok: false, error: '"controls" must be an array' };
  }
  if (doc.form_version !== undefined && doc.form_version !== 1) {
    return { ok: false, error: 'unsupported form_version (expected 1)' };
  }
  return { ok: true, form: doc };
}

function serializeForm(form) {
  return JSON.stringify(form, null, 2) + '\n';
}

function controlById(form, id) {
  return (form.controls || []).find((c) => c && c.id === id) || null;
}

function uniqueId(form, base) {
  const taken = new Set((form.controls || []).map((c) => c && c.id));
  if (!taken.has(base)) return base;
  for (let i = 2; ; i++) {
    const candidate = `${base}_${i}`;
    if (!taken.has(candidate)) return candidate;
  }
}

function addControl(form, type, options = {}) {
  const kind = CONTROL_TYPES.includes(type) ? type : 'label';
  const size = DEFAULT_SIZE[kind];
  const id = uniqueId(form, options.id || `ctrl_${kind}`);
  const control = {
    id,
    type: kind,
    text: options.text !== undefined ? options.text : defaultText(kind),
    x: options.x !== undefined ? options.x : 16,
    y: options.y !== undefined ? options.y : 16,
    width: size.width,
    height: size.height,
  };
  form.controls.push(control);
  return control;
}

function defaultText(kind) {
  if (kind === 'label') return 'Label';
  if (kind === 'button') return 'Button';
  if (kind === 'textbox') return '';
  return '0';
}

function removeControl(form, id) {
  const index = form.controls.findIndex((c) => c && c.id === id);
  if (index < 0) return false;
  form.controls.splice(index, 1);
  return true;
}

function snapValue(value, grid) {
  if (!grid || grid <= 1) return Math.round(value);
  return Math.round(value / grid) * grid;
}

function moveControl(form, id, dx, dy, grid = 1) {
  const control = controlById(form, id);
  if (!control) return null;
  const x = Number.isFinite(control.x) ? control.x : 0;
  const y = Number.isFinite(control.y) ? control.y : 0;
  control.x = Math.max(0, snapValue(x + dx, grid));
  control.y = Math.max(0, snapValue(y + dy, grid));
  return control;
}

/* Apply a property edit. `patch` only carries the keys the designer changed;
 * keys not present keep their value, and unknown keys stay on the object. */
function updateControl(form, id, patch) {
  const control = controlById(form, id);
  if (!control) return { ok: false, error: `no control with id '${id}'` };
  if (patch.type !== undefined) {
    if (!CONTROL_TYPES.includes(patch.type)) {
      return { ok: false, error: `unknown control type '${patch.type}'` };
    }
    control.type = patch.type;
  }
  if (patch.id !== undefined && patch.id !== control.id) {
    const wanted = String(patch.id).trim();
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(wanted)) {
      return { ok: false, error: 'control id must be an identifier' };
    }
    const clash = (form.controls || []).find((c) => c !== control && c && c.id === wanted);
    if (clash) return { ok: false, error: `control id '${wanted}' is already used` };
    control.id = wanted;
  }
  if (patch.text !== undefined) control.text = String(patch.text);
  for (const key of ['x', 'y', 'width', 'height']) {
    if (patch[key] !== undefined && Number.isFinite(Number(patch[key]))) {
      control[key] = Math.max(key === 'width' || key === 'height' ? 1 : 0, Math.round(Number(patch[key])));
    }
  }
  for (const key of ['on_click', 'on_change']) {
    if (patch[key] !== undefined) {
      const value = String(patch[key]);
      if (value === '') delete control[key];
      else control[key] = value;
    }
  }
  return { ok: true, control };
}

/* Hit test used by the webview canvas (topmost control wins). */
function hitTest(form, px, py) {
  const controls = form.controls || [];
  for (let i = controls.length - 1; i >= 0; i--) {
    const c = controls[i];
    if (!c) continue;
    const x = Number(c.x) || 0;
    const y = Number(c.y) || 0;
    const w = Number(c.width) || 0;
    const h = Number(c.height) || 0;
    if (px >= x && px <= x + w && py >= y && py <= y + h) return c;
  }
  return null;
}

module.exports = {
  CONTROL_TYPES,
  DEFAULT_SIZE,
  parseForm,
  serializeForm,
  controlById,
  uniqueId,
  addControl,
  removeControl,
  moveControl,
  updateControl,
  hitTest,
  snapValue,
};
