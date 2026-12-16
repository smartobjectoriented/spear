#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Prepare the paired SPEAR extension and Playwright MCP on the Linux host."""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PIN = json.loads((ROOT / "extension/upstream.json").read_text())
PW = ROOT / "playwright"

def run(*args, cwd=None, env=None):
    subprocess.run(args, cwd=cwd, env=env, check=True)

def verify_pin():
    key = base64.b64decode(PIN["publicKey"], validate=True)
    extension_id = hashlib.sha256(key).hexdigest()[:32].translate(
        str.maketrans("0123456789abcdef", "abcdefghijklmnop"))
    if extension_id != PIN["extensionId"]:
        raise SystemExit("SPEAR Chrome public key / ID mismatch")

def verify_lock():
    lock = json.loads((PW / "package-lock.json").read_text())
    expected = {"@playwright/mcp": PIN["mcpVersion"],
                "playwright": PIN["playwrightVersion"],
                "playwright-core": PIN["playwrightVersion"]}
    for name, version in expected.items():
        p = lock["packages"].get("node_modules/" + name, {})
        if p.get("version") != version or not p.get("integrity", "").startswith("sha512-"):
            raise SystemExit("Missing or incompatible locked dependency: " + name)

def patch_core_bundle(core):
    # MCP 0.0.86 loads coreBundle, not lib/tools/utils/extension.js.
    source = core.read_text(encoding="utf-8")
    old, new = PIN["upstreamExtensionId"], PIN["extensionId"]
    if source.count(old) != 1 or source.count(new) != 0:
        raise SystemExit("Unexpected extension ID occurrences in coreBundle.js")
    core.write_text(source.replace(old, new, 1), encoding="utf-8")
    return new


def install_playwright():
    if not (PW / "package-lock.json").is_file():
        raise SystemExit("Missing reviewed package-lock.json; generate it on the host with npm install --package-lock-only --ignore-scripts, then review and commit it")
    verify_lock()
    env = dict(os.environ, PLAYWRIGHT_SKIP_BROWSER_DOWNLOAD="1")
    run("npm", "ci", "--ignore-scripts", "--no-audit", "--no-fund", cwd=PW, env=env)
    for name, version in (("@playwright/mcp", PIN["mcpVersion"]),
                          ("playwright-core", PIN["playwrightVersion"]),
                          ("playwright", PIN["playwrightVersion"])):
        p = PW / "node_modules" / name / "package.json"
        if json.loads(p.read_text())["version"] != version:
            raise SystemExit("Installed package version mismatch: " + name)
    new = patch_core_bundle(PW / "node_modules/playwright-core/lib/coreBundle.js")
    (PW / "node_modules/.spear-chrome-pair.json").write_text(
        json.dumps({"revision": PIN["revision"], "extensionId": new,
                    "mcpVersion": PIN["mcpVersion"]}) + "\n")

def build_extension():
    with tempfile.TemporaryDirectory(prefix="spear-chrome-source-") as work:
        upstream = Path(work) / "playwright"
        run("git", "init", str(upstream))
        run("git", "fetch", "--depth=1", PIN["repository"], PIN["revision"], cwd=upstream)
        run("git", "checkout", "--detach", "FETCH_HEAD", cwd=upstream)
        sha = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=upstream, text=True).strip()
        if sha != PIN["revision"]:
            raise SystemExit("Unexpected upstream revision")
        extension = upstream / "packages/extension"
        manifest_path = extension / "manifest.json"
        manifest = json.loads(manifest_path.read_text())
        if manifest["version"] != PIN["extensionVersion"]:
            raise SystemExit("Unexpected upstream extension version")
        manifest["name"] = "SPEAR Chrome"
        manifest["description"] = "SPEAR browser automation (derived from Playwright Extension)"
        manifest["action"]["default_title"] = "SPEAR Chrome"
        manifest["key"] = PIN["publicKey"]
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
        env = dict(os.environ, PLAYWRIGHT_SKIP_BROWSER_DOWNLOAD="1")
        run("npm", "ci", "--ignore-scripts", "--no-audit", "--no-fund", cwd=upstream, env=env)
        run("npm", "run", "build", cwd=upstream, env=env)
        dist = extension / "dist"
        if not (dist / "lib/background.mjs").is_file() or not (dist / "connect.html").is_file():
            raise SystemExit("Incomplete extension build")
        # Preserve upstream attribution and identify modified manifest.
        shutil.copy2(upstream / "LICENSE", dist / "LICENSE")
        shutil.copy2(upstream / "NOTICE", dist / "NOTICE")
        (dist / "SPEAR-ORIGIN.txt").write_text(
            "Derived from Microsoft Playwright, packages/extension, Apache-2.0.\n"
            + "Revision: " + PIN["revision"] + "\n"
            + "SPEAR modifies manifest name, description, action title and public key.\n")
        target = ROOT / "extension/dist"
        if target.exists():
            raise SystemExit("extension/dist already exists; remove old build explicitly before rebuilding")
        shutil.copytree(dist, target)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--playwright-only", action="store_true")
    args = parser.parse_args()
    verify_pin()
    install_playwright()
    if not args.playwright_only:
        build_extension()
    print("SPEAR Chrome paired components prepared")

if __name__ == "__main__":
    main()