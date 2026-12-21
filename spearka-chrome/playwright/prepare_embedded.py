#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# SPEARKA adaptations, applied only to a build copy of the pristine vendor tree.
import json
from pathlib import Path
import sys

REVISION = "3c14ce782706e0a5c474a7034e5eafbd4fe0b7a4"
VERSION = "1.66.0"
EXTENSION_VERSION = "0.7.0"
EXTENSION_ID = "iphfnodckehefkbbogbehalibopiehml"
UPSTREAM_ID = "mmlmfjhmonkocbjadbfplnigmagldckm"

def once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Pinned Playwright source differs: " + old[:80])
    return text.replace(old, new, 1)

def section(text, start, end, replacement):
    if text.count(start) != 1:
        raise ValueError("Pinned Playwright section differs: " + start[:80])
    a = text.index(start)
    b = text.index(end, a + len(start))
    return text[:a] + replacement + text[b:]

def patch_transport(text):
    text = once(text, "import { spawn } from 'child_process';",
                "import { spawn } from 'child_process';\n"
                "import { randomBytes } from 'crypto';\n"
                "import { promises as fs } from 'fs';")
    text = section(text,
        "export async function connectToExtension(",
        "// Accepts the one connection of the extension.",
        """// SPEARKA: the operator transfers a one-use endpoint to the extension.
export async function connectToExtension(progress: Progress, _extensionURL: ExtensionURL, _headers: Record<string, string>): Promise<ExtensionTransport> {
  const pairingFile = process.env.SPEARKA_CHROME_PAIR_FILE;
  if (!pairingFile || !path.isAbsolute(pairingFile))
    throw new Error('SPEARKA Chrome pairing is not available');
  const server = new ExtensionServer();
  const started = server.start();
  let published = false;
  try {
    const endpoint = await progress.race(started);
    // This file is in a controller-owned 0700 directory. Never put the
    // endpoint in model-visible progress, MCP responses, argv or logs.
    await fs.writeFile(pairingFile, endpoint + '\\n', { mode: 0o600, flag: 'wx' });
    published = true;
    progress.log('<extension> waiting for SPEARKA Chrome approval');
    return await progress.race(server.transport);
  } catch (error) {
    void started.catch(() => {}).then(() => server.stop());
    if (error instanceof TimeoutError)
      throw new TimeoutError('SPEARKA Chrome pairing timed out; approve a new request.');
    throw new Error('SPEARKA Chrome connection failed');
  } finally {
    if (published)
      await fs.unlink(pairingFile).catch(() => {});
  }
}

""")
    text = once(text, "private _path = " + chr(96) + "/extension/" + chr(36) + "{crypto.randomUUID()}" + chr(96) + ";",
                "private _path = '/extension/' + randomBytes(32).toString('hex');")
    text = once(text, "onUpgrade: () => undefined,",
        """onUpgrade: request => {
        if (this.transport.isDone() || request.url !== this._path ||
            request.headers.origin !== 'chrome-extension://'+playwrightExtensionId)
          return { error: 'HTTP/1.1 403 Forbidden\\r\\nConnection: close\\r\\n\\r\\n' };
        return undefined;
      },""")
    text = once(text, "isAllowedPathname: pathname => pathname === this._path,",
                "isAllowedPathname: pathname => !this.transport.isDone() && pathname === this._path,")
    return once(text, "this._wsServer.listen(0, undefined, '')",
                "this._wsServer.listen(0, '127.0.0.1', '')")

def patch_connect(text):
    text = once(text, "import { getOrCreateAuthToken } from './authToken';\n", "")
    text = section(text, "// Version 2 clients send", "const ConnectApp:",
        """// SPEARKA: only the paired, source-matched CDP protocol, never URL-token auto-approval.
const options: SessionOptions = {
  protocolVersion: 3,
  clientName: 'SPEARKA',
  tabGroup: { title: 'SPEARKA' },
  background: false,
  closeTabsOnDisconnect: false,
};

function validEndpoint(value: string): boolean {
  if (!/^ws:\\/\\/127\\.0\\.0\\.1:[1-9][0-9]{0,4}\\/extension\\/[0-9a-f]{64}$/.test(value))
    return false;
  try {
    const url = new URL(value);
    return Number(url.port) > 0 && Number(url.port) <= 65535;
  } catch {
    return false;
  }
}

""")
    text = once(text, "const ConnectApp: React.FC = () => {", """const APPROVAL_KEY = 'spearka-approval';

// The user approves SPEARKA once per Chrome session: session storage ends
// when Chrome closes. A later SPEARKA, of this launch or the next, gets the
// tabs given last, or the connect page itself as a blank tab.
async function rememberApproval(selection: Selection): Promise<void> {
  let tabIds = selection.tabIds ?? [];

  if (selection.groupId === undefined && !tabIds.length) {
    const self = await chrome.tabs.getCurrent();
    tabIds = self?.id ? [self.id] : [];
  }

  await chrome.storage.session.set({ [APPROVAL_KEY]: { tabIds } });
}

async function approvedSelection(): Promise<Selection | null> {
  const stored = await chrome.storage.session.get(APPROVAL_KEY);
  const approval = stored[APPROVAL_KEY] as { tabIds?: number[] } | undefined;

  if (!approval)
    return null;

  const open = await Promise.all((approval.tabIds ?? []).map(id => chrome.tabs.get(id).then(() => id, () => 0)));
  const tabIds = open.filter(id => id);
  return tabIds.length ? { tabIds } : {};
}

// SPEARKA works in front of the user: its tab active, its window focused.
async function focusTab(tabId: number): Promise<void> {
  const tab = await chrome.tabs.update(tabId, { active: true });

  if (tab?.windowId !== undefined)
    await chrome.windows.update(tab.windowId, { focused: true });

  // GNOME on Wayland ignores the request above: the host raises the window.
  await chrome.runtime.sendNativeMessage('ch.spearka.chrome', {
    action: 'focus', title: tab?.title ?? ''
  }).catch(() => undefined);
}

const ConnectApp: React.FC = () => {""")
    text = once(text, "const [selection, setSelection] = useState<Selection>({});",
                "const [selection, setSelection] = useState<Selection>({});\n"
                "  const [endpoint, setEndpoint] = useState('');\n"
                "  const [showEndpoint, setShowEndpoint] = useState(false);\n"
                "  const [nativeRequest, setNativeRequest] = useState<string | null>(null);")
    text = section(text, "  const connect = useCallback", "  useEffect(() => {",
        """  const connect = useCallback(async (selection: Selection, request: string | null = nativeRequest) => {
    setCandidates(null);
    setStatus({ type: 'connecting', message: 'Connecting to SPEARKA.' });
    try {
      if (request) {
        // Only an approval obtains the relay secret: the user's, or the one
        // they already gave this SPEARKA session.
        const response = await chrome.runtime.sendNativeMessage('ch.spearka.chrome', {
          action: 'claim', request
        });
        if (typeof response?.address !== 'string' || !validEndpoint(response.address))
          throw new Error('Pairing unavailable');
        const reply = await chrome.runtime.sendMessage<PageMessage>({
          type: 'connectionRequested', mcpRelayUrl: response.address
        });
        if (!reply?.success)
          throw new Error('Pairing refused');
        // Before connecting: given a blank tab, this page navigates away.
        await rememberApproval(selection);
      }
      const response = await chrome.runtime.sendMessage<PageMessage>({ type: 'connect', options, selection });
      if (!response?.success)
        throw new Error('Connection refused');
      setStatus({ type: 'connected', message: 'SPEARKA connected.' });
      return true;
    } catch {
      setNativeRequest(null);
      setStatus({ type: 'error', message: 'SPEARKA connection failed. Try the manual pairing address.' });
      return false;
    }
  }, [nativeRequest]);

""")
    text = section(text, "  useEffect(() => {\n    const start = async () => {", "  const toggleGroup =",
        """  const requestPairing = async () => {
    const relayUrl = endpoint.replace(/\\s+/g, '');
    setEndpoint('');
    setNativeRequest(null);
    if (!validEndpoint(relayUrl)) {
      setStatus({ type: 'error', message: 'Enter a valid SPEARKA pairing address.' });
      return;
    }
    try {
      // Reserve this page and fetch the list of candidate tabs. No socket
      // connection is made until the user explicitly presses Allow.
      const reply = await chrome.runtime.sendMessage<PageMessage>({ type: 'connectionRequested', mcpRelayUrl: relayUrl });
      if (!reply?.success)
        throw new Error('Pairing request refused');
      setStatus({ type: 'connecting', message: 'SPEARKA requests access to selected tabs.' });
      setCandidates(await chrome.runtime.sendMessage<PageMessage>({ type: 'getCandidates' }));
    } catch {
      setStatus({ type: 'error', message: 'SPEARKA pairing request failed.' });
    }
  };

  useEffect(() => {
    const request = new URLSearchParams(window.location.search).get('request');
    if (request && /^session-[0-9a-f]{32}\\.pair-[a-z0-9_]{8}-[0-9a-f]{32}$/.test(request)) {
      const prepare = async () => {
        try {
          const available = await chrome.runtime.sendMessage<PageMessage>({ type: 'getCandidates' });
          const response = await chrome.runtime.sendNativeMessage('ch.spearka.chrome', { action: 'ready', request });
          if (!response?.ready)
            throw new Error('Pairing unavailable');
          const self = await chrome.tabs.getCurrent();
          if (self?.id)
            await focusTab(self.id);
          // SPEARKA lets go of Chrome after each turn. Once approved in this
          // Chrome session, it comes back to its tabs without asking again.
          const approved = await approvedSelection();
          if (approved) {
            if (await connect(approved, request) && approved.tabIds?.length && self?.id) {
              await focusTab(approved.tabIds[0]);
              await chrome.tabs.remove(self.id);
            }
            return;
          }
          setNativeRequest(request);
          setStatus({ type: 'connecting', message: 'SPEARKA requests access to selected tabs.' });
          setCandidates(available);
        } catch {
          setStatus({ type: 'error', message: 'Automatic pairing unavailable. Enter the manual address.' });
        }
      };
      void prepare();
    }
    const keepalive = setInterval(() => void chrome.runtime.sendMessage<PageMessage>({ type: 'keepalive' }).catch(() => {}), 20_000);
    return () => clearInterval(keepalive);
  }, []);

""")
    text = once(text, "{status && <StatusBanner status={status} />}",
        """{status && <StatusBanner status={status} />}
        {(!status || status.type === 'error') && (
          <div className='card-body'>
            <label htmlFor='spearka-pairing'>One-use SPEARKA pairing address</label>
            <input id='spearka-pairing' type={showEndpoint ? 'text' : 'password'} autoComplete='off' spellCheck={false}
              value={endpoint} onChange={e => setEndpoint(e.target.value)} />
            <label><input type='checkbox' checked={showEndpoint}
              onChange={e => setShowEndpoint(e.target.checked)} /> Show address</label>
            <Button variant='primary' onClick={() => void requestPairing()}>Select tabs</Button>
          </div>
        )}""")
    text = section(text, "                Allowing this connection exposes", "\n              </div>",
        """                SPEARKA will control the selected tabs, including signed-in pages.
                Review the selection before allowing the connection. A new connection
                requires a fresh one-use pairing address and your approval.""")
    return text

def patch_broker(text):
    # Closing a pending selection must not make a WebSocket connection.
    text = once(text, "      const relayUrl = this._relayUrls.get(tabId);\n", "")
    text = once(text, "      if (relayUrl)\n        void this._reject(relayUrl, 'User closed the connect page');\n", "")
    return section(text, "  // The relay waits for the extension,", "  async request(", "")

def patch_manage(text):
    text = once(text, "import { AuthTokenSection } from './authToken';\n", "")
    text = once(text, "<PageHeader />", "<PageHeader />\n      <a href='connect.html'>Connect to SPEARKA</a>")
    return once(text, "      <AuthTokenSection />\n", "")

OVERLAY = Path(__file__).resolve().parent / "overlay"

def patch_session(text):
    text = once(text, "import { checkCdpMethod } from './cdpPolicy';",
                "import { checkCdpMethod } from './cdpPolicy';\nimport { isSpearkaCommand, runSpearkaCommand } from './spearkaCommands';")
    return once(text, "    checkCdpMethod(method);\n    const target = this._targetForSession(method, sessionId);",
                "    if (isSpearkaCommand(method))\n      return await runSpearkaCommand(method, params);\n"
                "    checkCdpMethod(method);\n    const target = this._targetForSession(method, sessionId);")

def patch_tools(text):
    text = once(text, "import webstorage from './webstorage';", "import webstorage from './webstorage';\nimport spearkaTools from './spearkaTools';")
    return once(text, "  ...webstorage,\n];", "  ...webstorage,\n  ...spearkaTools,\n];")

def patch_tab(text):
    text = once(text, "import { listWebMCPTools } from './webmcp';",
                "import { listWebMCPTools } from './webmcp';\nimport { spearkaPointing } from './spearkaCursor';")
    text = once(text, "        return { locator: this.page.locator(selector), resolved",
                "        return { locator: spearkaPointing(this.page, this.page.locator(selector)), resolved")
    return once(text, "          return { locator, resolved: resolved.toString(), selector: locatorSelector(resolved) };",
                "          return { locator: spearkaPointing(this.page, locator), resolved: resolved.toString(), selector: locatorSelector(resolved) };")

def patch_response(text):
    # The snapshot after an action went to a file in the controller's
    # private directory, which SPEARKA cannot read: say what to do instead.
    return once(text, "        if (snapshotToFile) {\n          const suggestedFilename",
                "        if (snapshotToFile && !this._includeSnapshotFileName) {\n"
                "          addSection('Snapshot', ['The page may have changed and the refs of earlier snapshots may be stale: "
                "call browser_snapshot before using a ref.']);\n"
                "        } else if (snapshotToFile) {\n          const suggestedFilename")

def patch_mouse(text):
    text = once(text, "import { defineTabTool } from './tool';",
                "import { defineTabTool } from './tool';\nimport { spearkaPointAt } from './spearkaCursor';")
    return once(text, "    await tab.waitForCompletion(async () => {\n      await tab.page.mouse.click(params.x, params.y, options);",
                "    await spearkaPointAt(tab.page, params.x, params.y);\n"
                "    await tab.waitForCompletion(async () => {\n      await tab.page.mouse.click(params.x, params.y, options);")

def patch_navigate(text):
    text = once(text, "import { defineTool, defineTabTool } from './tool';",
                "import { defineTool, defineTabTool } from './tool';\nimport { spearkaPause } from './spearkaCursor';")
    return once(text, "    const url = await tab.checkUrlAndNavigate(params.url);\n\n    response.setIncludeSnapshot();",
                "    const url = await tab.checkUrlAndNavigate(params.url);\n    await spearkaPause();\n\n    response.setIncludeSnapshot();")

def patch_owned_tab(text):
    # The frame follows the badge: on while SPEARKA's debugger is attached.
    text = once(text, "function showBadge(tabId: number, attached: boolean): void {\n",
                "function showBadge(tabId: number, attached: boolean): void {\n"
                "  showSpearkaFrame(tabId, attached);\n")
    return once(text, "import type { ClientSession } from './clientSession';\n",
                "import type { ClientSession } from './clientSession';\nimport { showSpearkaFrame } from './spearkaFrame';\n")

def patch_build(text):
    # The upstream full build installs a separate test runner solely for
    # its regression suite. Our vendor tree intentionally omits that suite.
    return section(text, "// Update test runner.", "// Build injected icons.",
                   "// SPEARKA: no separate upstream regression test runner.\n\n")

def main():
    root = Path(sys.argv[1]).resolve()
    old_pin = json.loads(Path(sys.argv[2]).read_text())
    if (root / "SPEARKA-UPSTREAM-REVISION").read_text().strip() != REVISION:
        raise SystemExit("Unexpected upstream revision")
    for name in ("LICENSE", "NOTICE", "package-lock.json"):
        if not (root / name).is_file():
            raise SystemExit("Missing vendored " + name)
    if json.loads((root / "package.json").read_text())["version"] != VERSION:
        raise SystemExit("Unexpected Playwright version")
    manifest = root / "packages/extension/manifest.json"
    data = json.loads(manifest.read_text())
    if data["version"] != EXTENSION_VERSION or old_pin["extensionId"] != EXTENSION_ID:
        raise SystemExit("Unexpected extension pin")
    data.update(name="SPEARKA Chrome", description="SPEARKA browser automation", key=old_pin["publicKey"])
    data["action"]["default_title"] = "SPEARKA Chrome"
    for permission in ("nativeMessaging", "history", "bookmarks", "downloads",
                       "browsingData", "contentSettings", "privacy", "storage", "scripting"):
        if permission not in data["permissions"]:
            data["permissions"].append(permission)
    chromium = root / "packages/playwright-core/src/server/chromium"
    backend = root / "packages/playwright-core/src/tools/backend"
    changes = {
        root / "utils/build/build.js": patch_build,
        chromium / "crExtensionTransport.ts": patch_transport,
        chromium / "crExtensionProfile.ts": lambda text: once(text, "'" + UPSTREAM_ID + "'", "'" + EXTENSION_ID + "'"),
        root / "packages/extension/src/ui/connect.tsx": patch_connect,
        root / "packages/extension/src/connectionBroker.ts": patch_broker,
        root / "packages/extension/src/ui/manage.tsx": patch_manage,
        root / "packages/extension/src/clientSession.ts": patch_session,
        root / "packages/extension/src/ownedTab.ts": patch_owned_tab,
        root / "packages/extension/src/ui/connect.html":
            lambda text: once(text, "<title>Connect to Playwright</title>", "<title>Connect to SPEARKA</title>"),
        backend / "tools.ts": patch_tools,
        backend / "tab.ts": patch_tab,
        backend / "mouse.ts": patch_mouse,
        backend / "response.ts": patch_response,
        backend / "navigate.ts": patch_navigate,
    }
    # Verify all anchors before modifying even the disposable build tree.
    outputs = {file: transform(file.read_text()) for file, transform in changes.items()}
    for file, contents in outputs.items():
        file.write_text(contents)
    (backend / "spearkaTools.ts").write_text((OVERLAY / "spearkaTools.ts").read_text())
    (backend / "spearkaCursor.ts").write_text((OVERLAY / "spearkaCursor.ts").read_text())
    (root / "packages/extension/src/spearkaCommands.ts").write_text((OVERLAY / "spearkaCommands.ts").read_text())
    (root / "packages/extension/src/spearkaFrame.ts").write_text((OVERLAY / "spearkaFrame.ts").read_text())
    manifest.write_text(json.dumps(data, indent=2) + "\n")
    print("Prepared SPEARKA Chrome from Playwright " + VERSION)

if __name__ == "__main__":
    main()
