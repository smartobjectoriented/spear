# SPEAR Chrome

SPEAR's browser component: an extension derived from Microsoft Playwright
(Apache-2.0), full pinned Playwright MCP on the Linux host, and a private
Unix socket gateway for SPEAR. No Native Messaging, no MCP process in the
container, no public TCP MCP endpoint. Playwright's own extension connection
uses its local loopback transport.

- extension/: upstream revision, branding and extension build.
- playwright/: npm dependency and reviewed lockfile (node_modules ignored).
- host/: host MCP gateway and stdio socket relay (relay runs in container).
- installer/: host preparation; never automatically downloads at session startup.
- tests/: focused offline checks.

## Host preparation (initial development)

Requires Linux, Python 3, Git, Node >=20 and npm. The pinned npm dependency
is @playwright/mcp 0.0.86, which depends on Playwright 1.66.0-alpha-2026-11-18.
The corresponding scheduled publish run on 18 November 2026 used revision
8124fc39233c4c349b9dbebd4abc4103738eae81 (extension 0.5.0).
See extension/upstream.json and the linked publish run.

A maintainer must first generate and review the lockfile once, on the host:
    cd spear-chrome/playwright
    npm install --package-lock-only --ignore-scripts --no-audit --no-fund
    cd ../..
Then commit the lockfile after checking versions and integrity fields. All
normal installations use npm ci, with integrity verification. The installer
fails closed without the reviewed lockfile. From the checkout root:
    python3 spear-chrome/installer/prepare.py

In Chrome open chrome://extensions, enable developer mode and Load unpacked
spear-chrome/extension/dist. Confirm SPEAR Chrome and the extension ID in
extension/upstream.json. The official extension may remain installed.
The installer adapts the pinned server's extension discovery to the SPEAR
ID only after npm ci. No automatic connection token is provided.

## Gateway (development)

The operator creates a private 0700 runtime directory outside the checkout,
e.g. under XDG_RUNTIME_DIR, and launches the gateway there:
    mkdir -m 700 "$XDG_RUNTIME_DIR/spear-chrome"
    python3 spear-chrome/host/gateway.py --socket "$XDG_RUNTIME_DIR/spear-chrome/browser.sock"

The relay connects to the mounted socket and forwards stdio; it cannot
start a Playwright process. The operator selects the tab in Chrome.
Only allowlisted methods/tools/arguments are exposed by the host.
No arbitrary code execution, uploads, cookies/storage or devtools.
The Linux peer UID must match the host operator.

Container mount and dedicated browser capability still need implementation
and validation. Do not mount the socket in a workspace or expose it through
generic terminal host reads: a read-only socket mount does not enforce an
MCP permission boundary. No claim of model integration until this is done.

Vision-coordinate tools are in scope; multimodal screenshots are a
subsequent step. The upstream extension/host build and real container smoke
test have not yet been validated in this branch.