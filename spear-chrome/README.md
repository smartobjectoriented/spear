# SPEAR Chrome

## Embedded architecture (in development)

The new source-built version is pinned to Microsoft Playwright v1.66.0,
commit 3c14ce782706e0a5c474a7034e5eafbd4fe0b7a4, with extension 0.7.0.
MCP is built from the same source via playwright-core's own "mcp" command,
not downloaded as a separate npm MCP package.

One maintainer imports the pinned build source into
src/client/browser/playwright/ (including the upstream lockfile, LICENSE
and NOTICE), reviews and commits that tree. The import omits upstream test
suites, examples, browser-engine patches, CI files and user-guide media.
API reference files needed by type generation and all npm workspaces stay.
SPEAR-specific adaptations remain outside the upstream source directory:

    bash spear-chrome/playwright/vendor.sh

The new Docker target compiles Node-based MCP and SPEAR Chrome together.
There is no npm or Node installation on the operator's host, and no download
at runtime. The build applies prepare_embedded.py to a disposable copy of
the pinned tree. From the checkout root:

    docker buildx build --load --target browser-code --build-context repo=. \
        -f docker/Dockerfile.harness -t spear:browser-code client

Use this code image with the existing project/content image through
Dockerfile.code. The browser-harness target is also available for a complete
harness image. The established code/harness targets remain unchanged until
the new end-to-end test passes.

Extract /run/spear-browser/extension from the resulting image with docker cp
and load the unpacked extension in Chrome. Its ID remains
iphfnodckehefkbbogbehalibopiehml. No host gateway, systemd service, or
--browser-socket is required with the embedded image. The controller starts
the stdio filter and Node child lazily; SAFE and offline still refuse browser.

On the first browser action the server listens on 127.0.0.1 and publishes a
one-use, 256-bit secret pairing address in a private controller directory.
The launcher scripts/docker/spear provides automatic pairing when started
on the local graphical host with the SPEAR checkout available. Its standard
Python helper (spear-chrome/host/native_messaging.py) registers ch.spear.chrome
under ~/.config/google-chrome/NativeMessagingHosts and Chromium when present.
The manifest allows only the SPEAR extension origin. A private, executable
snapshot of the helper is used rather than executing model-writable source
on the host. It and the manifests disappear after the last launcher exits;
stale registrations are recovered at the next launch. No permanent service,
Node.js, npm or manual host registration is needed.

The watcher obtains public request identifiers via docker exec against the
full container ID recorded by its own docker run --cidfile. It opens the
extension approval page in the running browser, using only a public request
identifier in the URL and Chrome's arguments. Only clicking Allow requests
the WebSocket secret via Chrome Native Messaging; neither the model nor
launcher output receives it. Concurrent launchers share the manifest but
route each request to its original container and pairing generation.

If Chrome is not running or automatic pairing is unavailable, a local
interactive spear-chat displays the manual address on its controlling
terminal. Do not record the terminal during manual pairing. Bridge and
piped sessions deliberately never print that secret to their recorded
console; use a separate trusted operator terminal for the fallback:

    docker exec -it <spear-container> python3 -I /run/spear-browser/show_pairing.py

Open SPEAR Chrome, choose Connect to SPEAR, paste the address, select tabs,
then Allow. Approval remains manual in both cases; the extension opens the
WebSocket only after approval. The address expires on connection or after
the five-minute approval window. Never paste it into chat. The security
boundary does not defend against a privileged host process or an operator's
own Docker-capable account, which can inspect the container directly.

The controller-owned stdio filter reuses the existing tool and argument
allowlist. The private directory stays outside terminal binds; the sandbox
already uses separate network/PID namespaces and slirp4netns
--disable-host-loopback. Actual source build, extension-origin verification
and sandbox/host connection denial must be tested before switching defaults.

## Legacy host POC (retained for comparison until validation)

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
The Linux peer UID must match the host operator. Each Playwright backend
runs in a private 0700 temporary directory beside the socket, outside the
checkout. Its generated page snapshots and console artifacts are removed
when the MCP session ends; they must never be committed.

## Container and model tools

With a rebuilt harness image, launch SPEAR with:
    spear --browser-socket "$XDG_RUNTIME_DIR/spear-chrome/browser.sock" --auto

The launcher mounts only the socket at /run/spear-browser/browser.sock;
the relay is shipped in the image. Keep the socket outside all other host
mounts. The browser capability is available in ASK and AUTO, absent in SAFE
and offline sessions. ASK confirms browser actions. Missing socket or relay
disables the tools. The controller offers browser_list and browser_call;
the terminal sandbox refuses mounts reaching the controller directory.
The real container smoke test is still required before declaring integration
validated.

Vision-coordinate tools are in scope; multimodal screenshots are a
subsequent step. The upstream extension/host build and real container smoke
test have not yet been validated in this branch.