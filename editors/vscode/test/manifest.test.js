'use strict';

const test = require('node:test');
const assert = require('node:assert');
const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..');

function readJson(rel) {
  return JSON.parse(fs.readFileSync(path.join(ROOT, rel), 'utf8'));
}

test('package.json is a well-formed extension manifest', () => {
  const pkg = readJson('package.json');
  assert.equal(pkg.name, 'cosmic-asm');
  assert.ok(pkg.version.startsWith('22.'));
  assert.equal(pkg.main, './src/extension.js');
  const languages = pkg.contributes.languages;
  assert.deepEqual(languages.map((l) => l.id), ['cosmic-asm', 'cosmic-cgui']);
  const asm = languages.find((l) => l.id === 'cosmic-asm');
  assert.ok(asm.extensions.includes('.cos'));
  for (const file of [asm.configuration, pkg.contributes.grammars[0].path, pkg.contributes.grammars[1].path,
    pkg.contributes.snippets[0].path, pkg.contributes.jsonValidation[0].url]) {
    assert.ok(fs.existsSync(path.join(ROOT, file)), `missing ${file}`);
  }
});

test('every contributed command is registered in extension.js', () => {
  const pkg = readJson('package.json');
  const source = fs.readFileSync(path.join(ROOT, 'src', 'extension.js'), 'utf8');
  for (const cmd of pkg.contributes.commands) {
    assert.ok(source.includes(`registerCommand('${cmd.command}'`), `command not registered: ${cmd.command}`);
  }
  for (const ev of pkg.activationEvents) {
    if (ev.startsWith('onCommand:')) {
      const cmd = ev.slice('onCommand:'.length);
      assert.ok(pkg.contributes.commands.some((c) => c.command === cmd), `activation event without command: ${ev}`);
    }
  }
});

test('grammars are valid TextMate grammars', () => {
  for (const rel of ['syntaxes/cosmic-asm.tmLanguage.json', 'syntaxes/cgui.tmLanguage.json',
    'syntaxes/builtins.tmLanguage.json']) {
    const grammar = readJson(rel);
    assert.ok(typeof grammar.scopeName === 'string' && grammar.scopeName.length > 0, rel);
    if (Array.isArray(grammar.patterns)) assert.ok(grammar.patterns.length > 0, rel);
  }
  const asm = readJson('syntaxes/cosmic-asm.tmLanguage.json');
  assert.equal(asm.scopeName, 'source.cosmic');
  for (const rule of asm.patterns) {
    assert.ok(asm.repository[rule.include.replace(/^#/, '')], `dangling include ${rule.include}`);
  }
});

test('snippets and schema are valid JSON with the expected shape', () => {
  const snippets = readJson('snippets/cosmic.json');
  const names = Object.keys(snippets);
  assert.ok(names.length >= 8);
  for (const name of names) {
    const s = snippets[name];
    assert.ok(typeof s.prefix === 'string' && s.prefix.length > 0, name);
    assert.ok(Array.isArray(s.body) && s.body.length > 0, name);
  }
  const schema = readJson('schemas/cgui.schema.json');
  assert.equal(schema.type, 'object');
  assert.ok(schema.properties.controls);
  const control = schema.definitions.control;
  assert.deepEqual(control.properties.type.enum, ['label', 'button', 'textbox', 'checkbox']);
});

test('builtins data is populated and agrees with the VM table', () => {
  const data = readJson('data/builtins.json');
  assert.ok(Array.isArray(data.builtins) && data.builtins.length > 300);
  const names = new Set(data.builtins.map((b) => b.name));
  for (const expected of ['text_concat', 'array_len', 'matrix_mul', 'to_text', 'sin', 'text_join']) {
    assert.ok(names.has(expected), `missing builtin ${expected}`);
  }
  const grammar = readJson('syntaxes/builtins.tmLanguage.json');
  assert.equal(grammar.injectionSelector, 'L:source.cosmic -comment -string');
  const match = grammar.patterns[0].match;
  for (const expected of ['text_concat', 'array_len']) {
    assert.ok(match.includes(expected), `injection grammar lacks ${expected}`);
  }
});

test('cguiModel stays free of the vscode module', () => {
  const source = fs.readFileSync(path.join(ROOT, 'src', 'cguiModel.js'), 'utf8');
  assert.ok(!/require\(['"]vscode['"]\)/.test(source));
});
