'use strict';

const crypto = require('crypto');

/* Renders the .cgui designer webview. The page owns only view state; every
 * structural change is sent back to the extension (which edits the document
 * through WorkspaceEdit and posts the re-parsed form). */

function renderHtml(webview) {
  const nonce = crypto.randomBytes(16).toString('base64');
  const csp = [
    "default-src 'none'",
    `style-src ${webview.cspSource} 'unsafe-inline'`,
    `script-src 'nonce-${nonce}'`,
  ].join('; ');

  return `<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta http-equiv="Content-Security-Policy" content="${csp}">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Cosmic GUI Designer</title>
<style>
  html, body { height: 100%; margin: 0; font-family: var(--vscode-font-family, sans-serif); font-size: 12px; color: var(--vscode-foreground); background: var(--vscode-editor-background); }
  #root { display: flex; flex-direction: column; height: 100%; }
  #toolbar { display: flex; gap: 6px; align-items: center; padding: 6px 8px; border-bottom: 1px solid var(--vscode-panel-border, #444); flex-wrap: wrap; }
  #toolbar button { cursor: pointer; }
  #main { display: flex; flex: 1; min-height: 0; }
  #stage { flex: 1; overflow: auto; padding: 12px; background: repeating-linear-gradient(0deg, transparent 0 7px, rgba(128,128,128,0.15) 7px 8px), repeating-linear-gradient(90deg, transparent 0 7px, rgba(128,128,128,0.15) 7px 8px); }
  #canvas { background: var(--vscode-editor-background, #fff); box-shadow: 0 0 0 1px var(--vscode-panel-border, #888); display: block; }
  #side { width: 250px; border-left: 1px solid var(--vscode-panel-border, #444); padding: 8px; overflow: auto; }
  #side label { display: block; margin-top: 6px; }
  #side input, #side select { width: 100%; box-sizing: border-box; }
  #error { display: none; padding: 6px 8px; background: #7a1f1f; color: #fff; }
  .row { display: flex; gap: 6px; }
  .row > * { flex: 1; }
  #hint { opacity: 0.75; margin-top: 10px; line-height: 1.5; }
</style>
</head>
<body>
<div id="root">
  <div id="toolbar">
    <strong>Cosmic .cgui</strong>
    <button data-add="label">+ label</button>
    <button data-add="button">+ button</button>
    <button data-add="textbox">+ textbox</button>
    <button data-add="checkbox">+ checkbox</button>
    <label><input type="checkbox" id="snap" checked> snap 8px</label>
    <button id="remove">Delete selected</button>
    <button id="reload">Reload from text</button>
  </div>
  <div id="error"></div>
  <div id="main">
    <div id="stage"><canvas id="canvas" width="480" height="320"></canvas></div>
    <div id="side">
      <div id="props">
        <label>id <input id="p_id" type="text"></label>
        <label>type
          <select id="p_type">
            <option value="label">label</option>
            <option value="button">button</option>
            <option value="textbox">textbox</option>
            <option value="checkbox">checkbox</option>
          </select>
        </label>
        <label>text <input id="p_text" type="text"></label>
        <div class="row">
          <label>x <input id="p_x" type="number"></label>
          <label>y <input id="p_y" type="number"></label>
        </div>
        <div class="row">
          <label>width <input id="p_w" type="number"></label>
          <label>height <input id="p_h" type="number"></label>
        </div>
        <label>on_click <input id="p_on_click" type="text"></label>
        <label>on_change <input id="p_on_change" type="text"></label>
        <p><button id="apply">Apply changes</button></p>
      </div>
      <div id="hint">Drag controls on the canvas to move them, or edit the fields and press Apply. Unknown JSON fields are preserved.</div>
    </div>
  </div>
</div>
<script nonce="${nonce}">
(function () {
  const vscode = acquireVsCodeApi();
  const canvas = document.getElementById('canvas');
  const ctx = canvas.getContext('2d');
  const errorBar = document.getElementById('error');
  const snapBox = document.getElementById('snap');
  let form = { form_version: 1, name: 'form', title: 'form', width: 480, height: 320, controls: [] };
  let selectedId = null;
  let drag = null;

  function snapValue(v, grid) {
    if (!grid || grid <= 1) return Math.round(v);
    return Math.round(v / grid) * grid;
  }
  function hitTest(px, py) {
    const controls = form.controls || [];
    for (let i = controls.length - 1; i >= 0; i--) {
      const c = controls[i];
      const x = Number(c.x) || 0, y = Number(c.y) || 0;
      const w = Number(c.width) || 0, h = Number(c.height) || 0;
      if (px >= x && px <= x + w && py >= y && py <= y + h) return c;
    }
    return null;
  }
  function selected() {
    return (form.controls || []).find(function (c) { return c.id === selectedId; }) || null;
  }
  function showError(message) {
    if (message) { errorBar.textContent = 'cgui: ' + message; errorBar.style.display = 'block'; }
    else { errorBar.style.display = 'none'; }
  }

  function draw() {
    const w = Number(form.width) || 480, h = Number(form.height) || 320;
    canvas.width = w; canvas.height = h;
    ctx.clearRect(0, 0, w, h);
    ctx.fillStyle = getComputedStyle(document.body).backgroundColor || '#fff';
    ctx.fillRect(0, 0, w, h);
    ctx.font = '12px sans-serif';
    ctx.textBaseline = 'middle';
    (form.controls || []).forEach(function (c) {
      const x = Number(c.x) || 0, y = Number(c.y) || 0;
      const cw = Number(c.width) || 0, ch = Number(c.height) || 0;
      if (drag && drag.id === c.id) { drag.previewX = x + drag.dx; drag.previewY = y + drag.dy; }
      const dx = drag && drag.id === c.id ? drag.dx : 0;
      const dy = drag && drag.id === c.id ? drag.dy : 0;
      const rx = x + dx, ry = y + dy;
      if (c.type === 'button') {
        ctx.fillStyle = '#d8d8d8'; ctx.fillRect(rx, ry, cw, ch);
        ctx.strokeStyle = '#666'; ctx.strokeRect(rx + 0.5, ry + 0.5, cw - 1, ch - 1);
        ctx.fillStyle = '#111'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
        ctx.fillText(String(c.text || ''), rx + cw / 2, ry + ch / 2);
      } else if (c.type === 'textbox') {
        ctx.fillStyle = '#ffffff'; ctx.fillRect(rx, ry, cw, ch);
        ctx.strokeStyle = '#888'; ctx.strokeRect(rx + 0.5, ry + 0.5, cw - 1, ch - 1);
        ctx.fillStyle = '#111'; ctx.textAlign = 'left'; ctx.fillText(String(c.text || ''), rx + 6, ry + ch / 2);
      } else if (c.type === 'checkbox') {
        const box = Math.min(16, ch);
        ctx.strokeStyle = '#666'; ctx.strokeRect(rx + 0.5, ry + (ch - box) / 2 + 0.5, box - 1, box - 1);
        if (String(c.text) === '1') {
          ctx.beginPath();
          ctx.moveTo(rx + 3, ry + ch / 2); ctx.lineTo(rx + box / 2 - 1, ry + ch / 2 + box / 2 - 3);
          ctx.lineTo(rx + box - 3, ry + ch / 2 - box / 2 + 3);
          ctx.stroke();
        }
        ctx.fillStyle = '#111'; ctx.textAlign = 'left'; ctx.fillText(c.id || '', rx + box + 6, ry + ch / 2);
      } else {
        ctx.fillStyle = '#111'; ctx.textAlign = 'left'; ctx.fillText(String(c.text || ''), rx + 2, ry + ch / 2);
      }
      if (c.id === selectedId) {
        ctx.save();
        ctx.setLineDash([4, 3]);
        ctx.strokeStyle = '#2d7ff9';
        ctx.lineWidth = 1.5;
        ctx.strokeRect(rx - 1.5, ry - 1.5, cw + 3, ch + 3);
        ctx.restore();
      }
    });
    if (drag) { /* keep drag preview state but no side effects */ }
  }

  function fillProps() {
    const c = selected();
    const ids = ['p_id', 'p_type', 'p_text', 'p_x', 'p_y', 'p_w', 'p_h', 'p_on_click', 'p_on_change'];
    ids.forEach(function (id) { document.getElementById(id).disabled = !c; });
    if (!c) {
      document.getElementById('p_id').value = '';
      document.getElementById('p_text').value = '';
      document.getElementById('p_x').value = '';
      document.getElementById('p_y').value = '';
      document.getElementById('p_w').value = '';
      document.getElementById('p_h').value = '';
      document.getElementById('p_on_click').value = '';
      document.getElementById('p_on_change').value = '';
      return;
    }
    document.getElementById('p_id').value = c.id || '';
    document.getElementById('p_type').value = c.type || 'label';
    document.getElementById('p_text').value = c.text === undefined ? '' : c.text;
    document.getElementById('p_x').value = c.x || 0;
    document.getElementById('p_y').value = c.y || 0;
    document.getElementById('p_w').value = c.width || 0;
    document.getElementById('p_h').value = c.height || 0;
    document.getElementById('p_on_click').value = c.on_click || '';
    document.getElementById('p_on_change').value = c.on_change || '';
  }

  function render() { draw(); fillProps(); }

  function canvasPoint(ev) {
    const rect = canvas.getBoundingClientRect();
    return {
      x: (ev.clientX - rect.left) * (canvas.width / rect.width),
      y: (ev.clientY - rect.top) * (canvas.height / rect.height),
    };
  }

  canvas.addEventListener('mousedown', function (ev) {
    const p = canvasPoint(ev);
    const c = hitTest(p.x, p.y);
    if (!c) { selectedId = null; render(); return; }
    selectedId = c.id;
    drag = { id: c.id, startX: p.x, startY: p.y, dx: 0, dy: 0 };
    render();
  });
  window.addEventListener('mousemove', function (ev) {
    if (!drag) return;
    const p = canvasPoint(ev);
    drag.dx = p.x - drag.startX;
    drag.dy = p.y - drag.startY;
    render();
  });
  window.addEventListener('mouseup', function () {
    if (!drag) return;
    const grid = snapBox.checked ? 8 : 1;
    const dx = snapValue(drag.dx, grid);
    const dy = snapValue(drag.dy, grid);
    const id = drag.id;
    drag = null;
    if (dx !== 0 || dy !== 0) vscode.postMessage({ type: 'move', id: id, dx: dx, dy: dy, grid: grid });
    render();
  });

  document.querySelectorAll('[data-add]').forEach(function (btn) {
    btn.addEventListener('click', function () {
      vscode.postMessage({ type: 'add', kind: btn.getAttribute('data-add') });
    });
  });
  document.getElementById('remove').addEventListener('click', function () {
    if (selectedId) vscode.postMessage({ type: 'remove', id: selectedId });
  });
  document.getElementById('reload').addEventListener('click', function () {
    vscode.postMessage({ type: 'refresh' });
  });
  document.getElementById('apply').addEventListener('click', function () {
    const c = selected();
    if (!c) return;
    const patch = {
      id: document.getElementById('p_id').value.trim(),
      type: document.getElementById('p_type').value,
      text: document.getElementById('p_text').value,
      x: Number(document.getElementById('p_x').value),
      y: Number(document.getElementById('p_y').value),
      width: Number(document.getElementById('p_w').value),
      height: Number(document.getElementById('p_h').value),
      on_click: document.getElementById('p_on_click').value,
      on_change: document.getElementById('p_on_change').value,
    };
    const wantedId = patch.id;
    vscode.postMessage({ type: 'update', id: c.id, patch: patch });
    selectedId = wantedId;
  });

  window.addEventListener('message', function (ev) {
    const msg = ev.data || {};
    if (msg.type === 'form') {
      form = msg.form || form;
      if (selectedId && !selected()) selectedId = null;
      showError('');
      render();
    } else if (msg.type === 'error') {
      showError(msg.message || 'invalid form');
    } else if (msg.type === 'select') {
      selectedId = msg.id || null;
      render();
    } else if (msg.type === 'ok') {
      showError('');
    }
  });

  vscode.postMessage({ type: 'ready' });
})();
</script>
</body>
</html>`;
}

module.exports = { renderHtml };
