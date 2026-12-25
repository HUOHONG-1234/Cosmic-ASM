# Cosmic ASM for VS Code

Language support for the Cosmic ASM language (`.cos`) and its `.cgui` form
files. This extension replaces CosmicIDE's editor: diagnostics, completion,
hover, go-to-definition, document symbols, run/build commands and a visual
`.cgui` designer, all driven by the `cosmic` CLI.

## Features

- **Syntax highlighting** for `.cos` (directives, value-spec braces `{...}`,
  `#export`/`#extern`/`#dll`, numbers, strings, keywords) and every VM builtin.
- **Diagnostics**: runs `cosmic check --json` on open/save (and optionally while
  typing) and maps errors to the editor.
- **Completion**: keywords, directives, `#%math` modes, VM builtins (438 of
  them, generated from `native/vm/builtins.c`) and functions in the file.
- **Hover / go-to-definition / document symbols / references** for functions,
  records, `#export` declarations and `#%include "path"` targets.
- **Commands** (also in the editor context menu):
  `Cosmic: Run File`, `Cosmic: Build Bytecode (.cbc)`,
  `Cosmic: Build Native Executable`, `Cosmic: Build DLL`,
  `Cosmic: Check File`, `Cosmic: Dump Bytecode`, `Cosmic: Stop Running Program`,
  `Cosmic: Select cosmic Executable`.
- **`.cgui` designer**: `Cosmic: Open .cgui Designer` renders the form on a
  canvas; drag controls (optional 8px snap), add/delete controls, edit
  `id/type/text/x/y/width/height/on_click/on_change` and apply. Edits are
  written back as text and unknown JSON fields are preserved.

## Settings

| Setting | Default | Meaning |
| --- | --- | --- |
| `cosmic.path` | `cosmic` | Path to the cosmic executable |
| `cosmic.optLevel` | `-O2` | Optimisation level for run/build |
| `cosmic.strict` | `false` | Pass `--strict` |
| `cosmic.tolerant` | `false` | Pass `--tolerant` |
| `cosmic.checkOnSave` | `true` | Run `cosmic check` on save/open |
| `cosmic.checkOnType` | `false` | Also check (debounced) while typing |

## Building the VSIX

```powershell
python scripts/package_vscode.py
```

This writes `dist/cosmic-asm-vscode-<version>.vsix` without needing npm or
`vsce`. Install with `code --install-extension dist/cosmic-asm-vscode-*.vsix`.
