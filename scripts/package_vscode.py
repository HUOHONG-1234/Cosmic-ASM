#!/usr/bin/env python3
"""Package editors/vscode into a valid .vsix without npm/vsce.

    python scripts/package_vscode.py [--out dist]

The archive contains [Content_Types].xml, extension.vsixmanifest and the
extension files under `extension/`. Standard library only.
"""

from __future__ import annotations

import argparse
import json
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXT_DIR = ROOT / "editors" / "vscode"

CONTENT_TYPES = """<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension=".json" ContentType="application/json"/>
  <Default Extension=".js" ContentType="application/javascript"/>
  <Default Extension=".md" ContentType="text/markdown"/>
  <Default Extension=".txt" ContentType="text/plain"/>
  <Default Extension=".vsixmanifest" ContentType="text/xml"/>
  <Default Extension=".xml" ContentType="text/xml"/>
</Types>
"""

INCLUDE_DIRS = ("src", "syntaxes", "snippets", "schemas", "data")
INCLUDE_FILES = ("package.json", "language-configuration.json", "README.md")


def manifest(pkg: dict) -> str:
    def esc(value: str) -> str:
        return (value.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
                .replace('"', "&quot;"))

    engine = pkg.get("engines", {}).get("vscode", "^1.85.0")
    tags = ",".join(pkg.get("keywords", []))
    cats = ",".join(pkg.get("categories", []))
    return f"""<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011" xmlns:d="http://schemas.microsoft.com/developer/vsx-schema-design/2011">
  <Metadata>
    <Identity Language="en-US" Id="{esc(pkg['name'])}" Version="{esc(pkg['version'])}" Publisher="{esc(pkg.get('publisher', 'cosmic'))}" />
    <DisplayName>{esc(pkg.get('displayName', pkg['name']))}</DisplayName>
    <Description xml:space="preserve">{esc(pkg.get('description', ''))}</Description>
    <Tags>{esc(tags)}</Tags>
    <Categories>{esc(cats)}</Categories>
    <GalleryFlags>Public</GalleryFlags>
    <Properties>
      <Property Id="Microsoft.VisualStudio.Code.Engine" Value="{esc(engine)}" />
      <Property Id="Microsoft.VisualStudio.Code.ExtensionDependencies" Value="" />
      <Property Id="Microsoft.VisualStudio.Code.ExtensionPack" Value="" />
    </Properties>
  </Metadata>
  <Installation>
    <InstallationTarget Id="Microsoft.VisualStudio.Code" />
  </Installation>
  <Dependencies />
  <Assets>
    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true" />
    <Asset Type="Microsoft.VisualStudio.Services.Content.Details" Path="extension/README.md" Addressable="true" />
  </Assets>
</PackageManifest>
"""


def collect() -> list[Path]:
    files: list[Path] = []
    for name in INCLUDE_FILES:
        p = EXT_DIR / name
        if p.is_file():
            files.append(p)
    for d in INCLUDE_DIRS:
        base = EXT_DIR / d
        if base.is_dir():
            files.extend(sorted(p for p in base.rglob("*") if p.is_file()))
    return files


def package(out_dir: Path) -> Path:
    pkg = json.loads((EXT_DIR / "package.json").read_text(encoding="utf-8"))
    files = collect()
    missing = [n for n in ("package.json", "src/extension.js", "README.md")
               if not (EXT_DIR / n).is_file()]
    if missing:
        raise SystemExit(f"package_vscode: missing files: {', '.join(missing)}")

    out_dir.mkdir(parents=True, exist_ok=True)
    vsix = out_dir / f"{pkg['name']}-vscode-{pkg['version']}.vsix"
    with zipfile.ZipFile(vsix, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("[Content_Types].xml", CONTENT_TYPES)
        zf.writestr("extension.vsixmanifest", manifest(pkg))
        for f in files:
            rel = f.relative_to(EXT_DIR).as_posix()
            zf.write(f, f"extension/{rel}")
    return vsix


def verify(vsix: Path) -> list[str]:
    """Re-open the archive and check the structure a VS Code install expects."""
    problems: list[str] = []
    with zipfile.ZipFile(vsix) as zf:
        names = set(zf.namelist())
        for required in ("[Content_Types].xml", "extension.vsixmanifest", "extension/package.json"):
            if required not in names:
                problems.append(f"missing {required}")
        if "extension.vsixmanifest" in names:
            manifest_text = zf.read("extension.vsixmanifest").decode("utf-8")
            for asset in ("extension/package.json", "extension/README.md"):
                if asset not in names:
                    problems.append(f"manifest asset absent: {asset}")
            if "Microsoft.VisualStudio.Code.Manifest" not in manifest_text:
                problems.append("manifest lacks the manifest asset entry")
        if "extension/package.json" in names:
            pkg = json.loads(zf.read("extension/package.json").decode("utf-8"))
            for rel in (pkg["main"].lstrip("./"),):
                if f"extension/{rel}" not in names:
                    problems.append(f"main entry missing: {rel}")
            for grammar in pkg["contributes"]["grammars"]:
                if f"extension/{grammar['path'].lstrip('./')}" not in names:
                    problems.append(f"grammar missing: {grammar['path']}")
            for snippet in pkg["contributes"]["snippets"]:
                if f"extension/{snippet['path'].lstrip('./')}" not in names:
                    problems.append(f"snippet missing: {snippet['path']}")
            for val in pkg["contributes"].get("jsonValidation", []):
                if f"extension/{val['url'].lstrip('./')}" not in names:
                    problems.append(f"schema missing: {val['url']}")
        if zf.testzip() is not None:
            problems.append("corrupt zip entry")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", default=str(ROOT / "dist"))
    args = ap.parse_args()
    vsix = package(Path(args.out))
    problems = verify(vsix)
    if problems:
        for p in problems:
            print(f"package_vscode: {p}", file=sys.stderr)
        return 1
    print(f"package_vscode: {vsix.relative_to(ROOT)} ({vsix.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
