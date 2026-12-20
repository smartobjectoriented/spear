#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Pack the extension into the .vsix file VS Code installs.

A .vsix is a zip archive with a manifest, and the extension has no dependency:
the standard library is enough, no npm. The same files give the same bytes.

    package.py VERSION OUTPUT
"""

import json
import sys
import zipfile
from pathlib import Path
from xml.sax.saxutils import escape, quoteattr

HERE = Path(__file__).resolve().parent
FILES = ["package.json", "README.md", "extension.js", "editor.js", "session.js",
         "settings.js"]

MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011">
  <Metadata>
    <Identity Language="en-US" Id={name} Version={version} Publisher={publisher}/>
    <DisplayName>{display}</DisplayName>
    <Description xml:space="preserve">{description}</Description>
    <Categories>{categories}</Categories>
    <Properties>
      <Property Id="Microsoft.VisualStudio.Code.Engine" Value={engine}/>
      <Property Id="Microsoft.VisualStudio.Code.ExtensionKind" Value={kind}/>
    </Properties>
  </Metadata>
  <Installation><InstallationTarget Id="Microsoft.VisualStudio.Code"/></Installation>
  <Dependencies/>
  <Assets>
    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true"/>
    <Asset Type="Microsoft.VisualStudio.Services.Content.Details" Path="extension/README.md" Addressable="true"/>
  </Assets>
</PackageManifest>
"""

TYPES = """<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">{types}</Types>
"""


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)

    # VS Code takes x.y.z only: a candidate is packed as its release.

    version, output = sys.argv[1].lstrip("v").split("-")[0], sys.argv[2]
    package = json.loads((HERE / "package.json").read_text(encoding="utf-8"))
    package["version"] = version
    names = FILES + sorted(f"media/{path.name}" for path in (HERE / "media").iterdir())
    contents = {f"extension/{name}": (HERE / name).read_bytes() for name in names}
    contents["extension/package.json"] = json.dumps(package, indent=2).encode()
    manifest = MANIFEST.format(
        name=quoteattr(package["name"]), version=quoteattr(version),
        publisher=quoteattr(package["publisher"]), display=escape(package["displayName"]),
        description=escape(package["description"]), categories=escape(",".join(package["categories"])),
        engine=quoteattr(package["engines"]["vscode"]), kind=quoteattr(",".join(package["extensionKind"])))
    suffixes = sorted({Path(name).suffix for name in contents} | {".vsixmanifest"})
    types = TYPES.format(types="".join(
        f'<Default Extension="{suffix}" ContentType="application/octet-stream"/>' for suffix in suffixes))
    entries = {"extension.vsixmanifest": manifest.encode(), "[Content_Types].xml": types.encode(), **contents}

    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in entries.items():
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, data)


if __name__ == "__main__":
    main()
