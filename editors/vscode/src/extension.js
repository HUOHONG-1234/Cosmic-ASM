'use strict';

const vscode = require('vscode');
const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');
const model = require('./cguiModel');
const webview = require('./cguiWebview');

const KEYWORDS = [
  'function', 'return', 'if', 'else', 'while', 'break', 'continue', 'goto', 'try', 'dog',
  'stop', 'start', 'block', 'kill', 'exit', 'var', 'let', 'set', 'record', 'operator',
  'array', 'bytes', 'push', 'in', 'up', 'ok', 'call', 'print', 'math_run', 'jump',
  'asm', 'dll', 'calldll', 'cdll', 'extern', 'export', 'link', 'gc', 'gc_pin', 'gc_unpin',
  'lock', 'unlock', 'sleep', 'ask', 'memory', 'proton', 'neutron', 'The_world',
  'require_ok', 'tape_create', 'tape_move', 'tape_read', 'tape_write', 'father',
];

const DIRECTIVES = [
  '#%math', '#%precision', '#%strict', '#%tolerant', '#%include', '#%asm', '#%target',
  '#%features', '#%memory', '#%maxlen', '#%namespace', '#%reassoc', '#%fma', '#%use',
  '#%on_oom', '#%no', '#dll', '#extern', '#export', '#link',
];

const MATH_MODES = ['float64', 'float32', 'int64', 'complex', 'decimal', 'rational'];

let output;
let diagnostics;
let statusItem;
let activeChild = null;
let builtins = [];
let builtinByName = new Map();

function loadBuiltins(extensionPath) {
  try {
    const file = path.join(extensionPath, 'data', 'builtins.json');
    const data = JSON.parse(fs.readFileSync(file, 'utf8'));
    builtins = Array.isArray(data.builtins) ? data.builtins : [];
    builtinByName = new Map(builtins.map((b) => [b.name, b]));
  } catch (err) {
    builtins = [];
    builtinByName = new Map();
  }
}

function config() {
  const cfg = vscode.workspace.getConfiguration('cosmic');
  return {
    cosmicPath: cfg.get('path', 'cosmic') || 'cosmic',
    optLevel: cfg.get('optLevel', '-O2'),
    strict: cfg.get('strict', false),
    tolerant: cfg.get('tolerant', false),
    checkOnSave: cfg.get('checkOnSave', true),
    checkOnType: cfg.get('checkOnType', false),
  };
}

function optArgs(cfg) {
  const args = [cfg.optLevel];
  if (cfg.strict) args.push('--strict');
  if (cfg.tolerant) args.push('--tolerant');
  return args;
}

function runCosmic(args, options = {}) {
  const cfg = config();
  return new Promise((resolve) => {
    const child = cp.spawn(cfg.cosmicPath, args, {
      cwd: options.cwd || (vscode.workspace.workspaceFolders && vscode.workspace.workspaceFolders.length
        ? vscode.workspace.workspaceFolders[0].uri.fsPath
        : undefined),
      shell: false,
    });
    let stdout = '';
    let stderr = '';
    child.stdout.on('data', (d) => { stdout += d.toString(); if (options.onStdout) options.onStdout(d.toString()); });
    child.stderr.on('data', (d) => { stderr += d.toString(); if (options.onStderr) options.onStderr(d.toString()); });
    child.on('error', (err) => resolve({ code: -1, stdout, stderr: stderr + String(err.message || err) }));
    child.on('close', (code) => resolve({ code: code === null ? -1 : code, stdout, stderr }));
    if (options.track) activeChild = child;
  });
}

function activeDocument() {
  const editor = vscode.window.activeTextEditor;
  if (!editor) {
    vscode.window.showWarningMessage('Cosmic: open a .cos file first.');
    return null;
  }
  if (editor.document.languageId !== 'cosmic-asm' && editor.document.languageId !== 'cosmic-cgui') {
    vscode.window.showWarningMessage('Cosmic: the active editor is not a .cos / .cgui file.');
    return null;
  }
  return editor.document;
}

function baseName(doc) {
  const fsPath = doc.uri.fsPath;
  const ext = path.extname(fsPath);
  return ext ? fsPath.slice(0, -ext.length) : fsPath;
}

/* ---------- diagnostics ---------- */

async function checkDocument(doc, { quiet = true } = {}) {
  if (!doc || doc.languageId !== 'cosmic-asm') return;
  const cfg = config();
  let file = doc.uri.fsPath;
  let temp = null;
  if (doc.isDirty) {
    temp = path.join(os.tmpdir(), `cosmic-check-${process.pid}-${Date.now()}.cos`);
    try {
      fs.writeFileSync(temp, doc.getText(), 'utf8');
      file = temp;
    } catch {
      temp = null;
    }
  }
  const res = await runCosmic(['check', '--json', ...(cfg.strict ? ['--strict'] : []),
    ...(cfg.tolerant ? ['--tolerant'] : []), file]);
  if (temp) { try { fs.unlinkSync(temp); } catch { /* ignore */ } }
  const collection = diagnostics;
  if (!collection) return;
  collection.delete(doc.uri);
  let parsed = null;
  try {
    parsed = JSON.parse(res.stdout.trim().split(/\r?\n/).pop() || '{}');
  } catch {
    parsed = null;
  }
  if (!parsed) {
    if (!quiet) output.appendLine(`cosmic check failed: ${res.stderr.trim() || 'no JSON output'}`);
    return;
  }
  const items = [];
  for (const d of parsed.diagnostics || []) {
    const line = Math.max(0, (Number(d.line) || 1) - 1);
    const range = new vscode.Range(line, 0, line, 1e4);
    const severity = d.severity === 'warning' ? vscode.DiagnosticSeverity.Warning : vscode.DiagnosticSeverity.Error;
    const item = new vscode.Diagnostic(range, String(d.message || 'error'), severity);
    item.source = 'cosmic';
    items.push(item);
  }
  collection.set(doc.uri, items);
  if (!quiet && items.length === 0) output.appendLine(`cosmic check: ${path.basename(file)}: ok`);
}

/* ---------- language features ---------- */

function docFunctions(doc) {
  const out = [];
  const re = /^\s*function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)/gm;
  const text = doc.getText();
  let m;
  while ((m = re.exec(text))) {
    const pos = doc.positionAt(m.index);
    out.push({ name: m[1], params: m[2].trim(), line: pos.line, character: m.index - text.lastIndexOf('\n', m.index - 1) - 1 });
  }
  return out;
}

function completionProvider() {
  return {
    provideCompletionItems(document, position) {
      const linePrefix = document.lineAt(position.line).text.slice(0, position.character);
      const items = [];
      const add = (label, kind, detail, insertText) => {
        const it = new vscode.CompletionItem(label, kind);
        if (detail) it.detail = detail;
        if (insertText) it.insertText = insertText;
        items.push(it);
      };
      if (/^\s*#%?\w*$/.test(linePrefix)) {
        for (const d of DIRECTIVES) add(d, vscode.CompletionItemKind.Keyword, 'directive');
      }
      if (linePrefix.includes('#')) {
        for (const d of DIRECTIVES) add(d, vscode.CompletionItemKind.Keyword, 'directive');
      }
      if (/#%math\s*=\s*\w*$/.test(linePrefix) || /#%precision\s*=\s*$/.test(linePrefix)) {
        for (const mode of MATH_MODES) add(mode, vscode.CompletionItemKind.Value, 'math mode');
      }
      for (const kw of KEYWORDS) add(kw, vscode.CompletionItemKind.Keyword);
      for (const b of builtins) {
        const it = new vscode.CompletionItem(b.name, vscode.CompletionItemKind.Function);
        if (b.signature) it.detail = b.signature;
        if (b.doc) it.documentation = b.doc;
        items.push(it);
      }
      for (const fn of docFunctions(document)) {
        const it = new vscode.CompletionItem(fn.name, vscode.CompletionItemKind.Function);
        it.detail = `${fn.name}(${fn.params})`;
        items.push(it);
      }
      return items;
    },
  };
}

function hoverProvider() {
  return {
    provideHover(document, position) {
      const range = document.getWordRangeAtPosition(position, /[A-Za-z_][A-Za-z0-9_]*/);
      if (!range) return undefined;
      const word = document.getText(range);
      const b = builtinByName.get(word);
      if (b) {
        const md = new vscode.MarkdownString();
        md.appendCodeblock(b.signature || `${b.name}()`, 'text');
        if (b.doc) md.appendMarkdown(b.doc);
        return new vscode.Hover(md, range);
      }
      const fn = docFunctions(document).find((f) => f.name === word);
      if (fn) {
        const md = new vscode.MarkdownString();
        md.appendCodeblock(`function ${fn.name}(${fn.params})`, 'cosmic');
        return new vscode.Hover(md, range);
      }
      if (KEYWORDS.includes(word)) return new vscode.Hover(`\`${word}\` (Cosmic keyword)`, range);
      return undefined;
    },
  };
}

function definitionProvider() {
  return {
    provideDefinition(document, position) {
      const lineText = document.lineAt(position.line).text;
      const inc = /#%include\s+"([^"]+)"/.exec(lineText);
      if (inc) {
        const target = path.resolve(path.dirname(document.uri.fsPath), inc[1]);
        if (fs.existsSync(target)) return new vscode.Location(vscode.Uri.file(target), new vscode.Position(0, 0));
        return undefined;
      }
      const range = document.getWordRangeAtPosition(position, /[A-Za-z_][A-Za-z0-9_]*/);
      if (!range) return undefined;
      const word = document.getText(range);
      if (/^\s*#%include/.test(lineText)) return undefined;
      const fn = docFunctions(document).find((f) => f.name === word);
      if (!fn) return undefined;
      return new vscode.Location(document.uri, new vscode.Position(fn.line, 0));
    },
  };
}

function symbolProvider() {
  return {
    provideDocumentSymbols(document) {
      const symbols = [];
      const text = document.getText();
      const fnRe = /^\s*function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)/gm;
      let m;
      while ((m = fnRe.exec(text))) {
        const line = document.positionAt(m.index).line;
        symbols.push(new vscode.DocumentSymbol(
          `${m[1]}(${m[2].trim()})`,
          'function',
          vscode.SymbolKind.Function,
          new vscode.Range(line, 0, line, 0),
          new vscode.Range(line, 0, line, m[0].length),
        ));
      }
      const exportRe = /^\s*#export\s+([A-Za-z_][A-Za-z0-9_]*)/gm;
      while ((m = exportRe.exec(text))) {
        const line = document.positionAt(m.index).line;
        symbols.push(new vscode.DocumentSymbol(
          `#export ${m[1]}`,
          'dll export',
          vscode.SymbolKind.Interface,
          new vscode.Range(line, 0, line, 0),
          new vscode.Range(line, 0, line, m[0].length),
        ));
      }
      const recordRe = /^\s*record\s+([A-Za-z_][A-Za-z0-9_]*)/gm;
      while ((m = recordRe.exec(text))) {
        const line = document.positionAt(m.index).line;
        symbols.push(new vscode.DocumentSymbol(
          m[1],
          'record',
          vscode.SymbolKind.Struct,
          new vscode.Range(line, 0, line, 0),
          new vscode.Range(line, 0, line, m[0].length),
        ));
      }
      return symbols;
    },
  };
}

function referenceProvider() {
  return {
    provideReferences(document, position) {
      const range = document.getWordRangeAtPosition(position, /[A-Za-z_][A-Za-z0-9_]*/);
      if (!range) return [];
      const word = document.getText(range);
      const locations = [];
      const text = document.getText();
      const re = new RegExp(`\\b${word.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}\\b`, 'g');
      let m;
      while ((m = re.exec(text))) {
        const pos = document.positionAt(m.index);
        locations.push(new vscode.Location(document.uri, new vscode.Range(pos, pos.translate(0, word.length))));
      }
      return locations;
    },
  };
}

/* ---------- commands ---------- */

async function cmdRun() {
  const doc = activeDocument();
  if (!doc) return;
  if (doc.isDirty) await doc.save();
  const cfg = config();
  if (activeChild) { try { activeChild.kill(); } catch { /* ignore */ } }
  output.show(true);
  output.appendLine(`> cosmic run ${path.basename(doc.uri.fsPath)} ${optArgs(cfg).join(' ')}`);
  await runCosmic(['run', doc.uri.fsPath, ...optArgs(cfg)], {
    track: true,
    onStdout: (t) => output.append(t),
    onStderr: (t) => output.append(t),
  });
  activeChild = null;
}

async function cmdBuild(kind) {
  const doc = activeDocument();
  if (!doc || doc.languageId !== 'cosmic-asm') return;
  if (doc.isDirty) await doc.save();
  const cfg = config();
  const base = baseName(doc);
  let args;
  let outPath;
  if (kind === 'cbc') {
    outPath = `${base}.cbc`;
    args = ['build', doc.uri.fsPath, '-o', outPath, ...optArgs(cfg)];
  } else if (kind === 'dll') {
    outPath = `${base}.dll`;
    args = ['build', doc.uri.fsPath, '--dll', '-o', outPath, ...optArgs(cfg)];
  } else {
    outPath = process.platform === 'win32' ? `${base}.exe` : base;
    args = ['build', doc.uri.fsPath, '--x64', '-o', outPath, ...optArgs(cfg)];
  }
  output.show(true);
  output.appendLine(`> cosmic ${args.join(' ')}`);
  const res = await runCosmic(args);
  if (res.stdout) output.append(res.stdout);
  if (res.stderr) output.append(res.stderr);
  if (res.code === 0) vscode.window.setStatusBarMessage(`Cosmic: built ${path.basename(outPath)}`, 4000);
  else vscode.window.showErrorMessage(`Cosmic build failed (exit ${res.code}). See the Cosmic output channel.`);
}

async function cmdCheck() {
  const doc = activeDocument();
  if (!doc) return;
  await checkDocument(doc, { quiet: false });
}

async function cmdDump() {
  const doc = activeDocument();
  if (!doc || doc.languageId !== 'cosmic-asm') return;
  if (doc.isDirty) await doc.save();
  const res = await runCosmic(['dump', doc.uri.fsPath]);
  output.show(true);
  if (res.stdout) output.append(res.stdout);
  if (res.stderr) output.append(res.stderr);
}

function cmdStop() {
  if (!activeChild) {
    vscode.window.showInformationMessage('Cosmic: nothing is running.');
    return;
  }
  try { activeChild.kill(); } catch { /* ignore */ }
  activeChild = null;
  output.appendLine('[stopped]');
}

async function cmdSelectExecutable() {
  const cfg = config();
  const picked = await vscode.window.showOpenDialog({
    canSelectMany: false,
    title: 'Select the cosmic executable',
    defaultUri: vscode.Uri.file(cfg.cosmicPath),
  });
  if (!picked || !picked.length) return;
  await vscode.workspace.getConfiguration('cosmic').update('path', picked[0].fsPath,
    vscode.workspace.workspaceFolders && vscode.workspace.workspaceFolders.length
      ? vscode.ConfigurationTarget.Workspace
      : vscode.ConfigurationTarget.Global);
  refreshStatus();
}

/* ---------- status bar ---------- */

async function refreshStatus() {
  if (!statusItem) return;
  const res = await runCosmic(['version', '--json']);
  let info = null;
  try { info = JSON.parse(res.stdout.trim()); } catch { info = null; }
  if (info && info.version) {
    statusItem.text = `Cosmic ${info.version}`;
    statusItem.tooltip = `${info.codename || ''} — click to select the cosmic executable`;
  } else {
    statusItem.text = 'Cosmic: not found';
    statusItem.tooltip = 'cosmic executable not found — set `cosmic.path`';
  }
}

/* ---------- .cgui designer ---------- */

const cguiPanels = new Map();

function openCguiDesigner(context, uri) {
  const doc = vscode.workspace.textDocuments.find((d) => d.uri.fsPath === uri.fsPath);
  const key = uri.fsPath;
  const existing = cguiPanels.get(key);
  if (existing) {
    existing.panel.reveal(vscode.ViewColumn.Beside);
    pushCguiForm(existing);
    return;
  }
  const panel = vscode.window.createWebviewPanel(
    'cosmic.cgui', `cgui: ${path.basename(key)}`, vscode.ViewColumn.Beside,
    { enableScripts: true, retainContextWhenHidden: true },
  );
  const entry = { panel, uri, doc };
  cguiPanels.set(key, entry);
  panel.webview.html = webview.renderHtml(panel.webview);

  const send = (message) => { try { panel.webview.postMessage(message); } catch { /* ignore */ } };
  const currentDoc = () => vscode.workspace.textDocuments.find((d) => d.uri.fsPath === key);

  const push = () => {
    const d = currentDoc();
    if (!d) { send({ type: 'error', message: 'the .cgui file is no longer open' }); return; }
    const parsed = model.parseForm(d.getText());
    if (!parsed.ok) { send({ type: 'error', message: parsed.error }); return; }
    send({ type: 'form', form: parsed.form });
  };
  entry.push = push;

  const applyEdit = async (mutate, reply) => {
    const d = currentDoc();
    if (!d) return;
    const parsed = model.parseForm(d.getText());
    if (!parsed.ok) { send({ type: 'error', message: parsed.error }); return; }
    const result = mutate(parsed.form);
    if (reply) send(reply(result));
    if (result && result.ok === false) return;
    const text = model.serializeForm(parsed.form);
    if (text === d.getText()) return;
    const edit = new vscode.WorkspaceEdit();
    edit.replace(d.uri, new vscode.Range(d.positionAt(0), d.positionAt(d.getText().length)), text);
    await vscode.workspace.applyEdit(edit);
  };

  panel.webview.onDidReceiveMessage(async (msg) => {
    if (!msg || typeof msg !== 'object') return;
    switch (msg.type) {
      case 'ready':
        push();
        break;
      case 'refresh':
        push();
        break;
      case 'add':
        await applyEdit((form) => model.addControl(form, msg.kind), (c) => ({ type: 'select', id: c.id }));
        push();
        break;
      case 'remove':
        await applyEdit((form) => { model.removeControl(form, msg.id); return { ok: true }; });
        push();
        break;
      case 'move':
        await applyEdit((form) => model.moveControl(form, msg.id, msg.dx, msg.dy, msg.grid || 1) || { ok: true });
        push();
        break;
      case 'update':
        await applyEdit((form) => model.updateControl(form, msg.id, msg.patch || {}),
          (r) => (r.ok ? { type: 'ok' } : { type: 'error', message: r.error }));
        push();
        break;
      default:
        break;
    }
  });

  panel.onDidDispose(() => cguiPanels.delete(key));

  const docListener = vscode.workspace.onDidChangeTextDocument((e) => {
    if (e.document.uri.fsPath === key) push();
  });
  panel.onDidDispose(() => docListener.dispose());

  push();
}

function pushCguiForm(entry) {
  if (entry && entry.push) entry.push();
}

/* ---------- activation ---------- */

function activate(context) {
  output = vscode.window.createOutputChannel('Cosmic');
  diagnostics = vscode.languages.createDiagnosticCollection('cosmic');
  statusItem = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 20);
  statusItem.command = 'cosmic.selectExecutable';
  statusItem.show();
  loadBuiltins(context.extensionPath);
  refreshStatus();

  const sel = { scheme: 'file', language: 'cosmic-asm' };
  context.subscriptions.push(
    output, diagnostics, statusItem,
    vscode.commands.registerCommand('cosmic.runFile', cmdRun),
    vscode.commands.registerCommand('cosmic.buildBytecode', () => cmdBuild('cbc')),
    vscode.commands.registerCommand('cosmic.buildExe', () => cmdBuild('exe')),
    vscode.commands.registerCommand('cosmic.buildDll', () => cmdBuild('dll')),
    vscode.commands.registerCommand('cosmic.checkFile', cmdCheck),
    vscode.commands.registerCommand('cosmic.dumpBytecode', cmdDump),
    vscode.commands.registerCommand('cosmic.stop', cmdStop),
    vscode.commands.registerCommand('cosmic.selectExecutable', cmdSelectExecutable),
    vscode.commands.registerCommand('cosmic.openCguiDesigner', () => {
      const editor = vscode.window.activeTextEditor;
      if (!editor || editor.document.languageId !== 'cosmic-cgui') {
        vscode.window.showWarningMessage('Cosmic: open a .cgui file first.');
        return;
      }
      openCguiDesigner(context, editor.document.uri);
    }),
    vscode.languages.registerCompletionItemProvider(sel, completionProvider(), '.', '#', '%'),
    vscode.languages.registerHoverProvider(sel, hoverProvider()),
    vscode.languages.registerDefinitionProvider(sel, definitionProvider()),
    vscode.languages.registerDocumentSymbolProvider(sel, symbolProvider()),
    vscode.languages.registerReferenceProvider(sel, referenceProvider()),
    vscode.workspace.onDidSaveTextDocument((doc) => {
      if (config().checkOnSave) checkDocument(doc, { quiet: true });
      const entry = cguiPanels.get(doc.uri.fsPath);
      if (entry) pushCguiForm(entry);
    }),
    vscode.workspace.onDidChangeTextDocument((e) => {
      if (!config().checkOnType || e.document.languageId !== 'cosmic-asm') return;
      clearTimeout(activate._timer);
      activate._timer = setTimeout(() => checkDocument(e.document, { quiet: true }), 400);
    }),
    vscode.workspace.onDidOpenTextDocument((doc) => {
      if (config().checkOnSave && doc.languageId === 'cosmic-asm' && doc.uri.scheme === 'file') {
        checkDocument(doc, { quiet: true });
      }
    }),
    vscode.workspace.onDidCloseTextDocument((doc) => {
      if (diagnostics) diagnostics.delete(doc.uri);
    }),
    vscode.workspace.onDidChangeConfiguration((e) => {
      if (e.affectsConfiguration('cosmic.path')) refreshStatus();
    }),
  );
}

function deactivate() {
  if (activeChild) { try { activeChild.kill(); } catch { /* ignore */ } }
  activeChild = null;
}

module.exports = { activate, deactivate };
