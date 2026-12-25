'use strict';

const test = require('node:test');
const assert = require('node:assert');
const webview = require('../src/cguiWebview');

test('designer html is self-contained with a CSP nonce', () => {
  const html = webview.renderHtml({ cspSource: 'vscode-resource:' });
  assert.ok(html.startsWith('<!DOCTYPE html>'));
  const m = /script-src 'nonce-([^']+)'/.exec(html);
  assert.ok(m, 'CSP nonce missing');
  assert.ok(html.includes(`<script nonce="${m[1]}">`));
  assert.ok(html.includes('acquireVsCodeApi'));
  assert.ok(html.includes("vscode.postMessage({ type: 'ready' })"));
  for (const kind of ['label', 'button', 'textbox', 'checkbox']) {
    assert.ok(html.includes(`data-add="${kind}"`), `missing add button for ${kind}`);
  }
});

test('designer html has balanced script and style blocks', () => {
  const html = webview.renderHtml({ cspSource: 'x' });
  assert.equal((html.match(/<script\b/g) || []).length, 1);
  assert.equal((html.match(/<\/script>/g) || []).length, 1);
  assert.equal((html.match(/<style>/g) || []).length, 1);
  assert.equal((html.match(/<\/style>/g) || []).length, 1);
});

test('each render uses a fresh nonce', () => {
  const a = /nonce-([^']+)/.exec(webview.renderHtml({ cspSource: 'x' }))[1];
  const b = /nonce-([^']+)/.exec(webview.renderHtml({ cspSource: 'x' }))[1];
  assert.notEqual(a, b);
});
