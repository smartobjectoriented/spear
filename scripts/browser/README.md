# Browser Use: host-only Playwright MCP POC

This is the first step, not a SPEAR provider or a container-to-host bridge.
It tests the exact MCP protocol version used by SPEAR against an existing
Chrome session. No work tab is modified: the operator approves a disposable
local page and the client checks its unique marker and URL before clicking.
No extension token is needed or read.

On the machine running Chrome (not inside the SPEAR container):

1. Have Python 3, Node.js 20 or later and npm/npx available.
2. Install the official Playwright extension:
   https://github.com/microsoft/playwright/blob/main/packages/extension/README.md
3. Keep Chrome running. From the SPEAR checkout, execute:

       python3 scripts/browser/playwright_mcp_poc.py

   This explicitly starts the pinned npm package @playwright/mcp@0.0.86
   with extension mode and --session-name SPEAR to identify the controlled
   tab group. npx may need to download it on the first run.
   For another Chrome profile use --profile-dir-name "Profile 1".
4. Open the displayed loopback URL in a new tab. Press Enter in the terminal,
   then approve ONLY that disposable tab in the extension's connection page.
5. Expect three PASS lines: MCP 2025-06-18 and required tools; selected Chrome
   tab is the POC page; real click, local POST and resulting page state.
   Exit 0 means the host POC passed. Close the disposable tab manually.
   If the selected tab is wrong, the test stops without a click.

Offline test (no Chrome, npm or network required):

    python3 -B -m unittest discover -s scripts/browser -p 'test_*.py'

The fixture HTTP listener binds only to 127.0.0.1 on a random port. Its
page contains no real user data. MCP traffic is newline-delimited JSON-RPC
on subprocess pipes; the POC calls only browser_snapshot and browser_click.
The server and subprocess are shut down when the test finishes. Raw page
snapshots and MCP error bodies are not printed. On failure, the last 20
stderr lines are represented by fixed diagnostic labels when recognized;
other details are withheld to avoid exposing page content or credentials.

Next: connect SPEAR's existing external capability gateway (stdio MCP,
protocol 2025-06-18) to a host-side provider over an operator-owned private
channel. That channel must not be exposed as an unrestricted browser API
to sandboxed terminal commands. Use explicit tool/argument allowlists,
session and tab approval, and fail-closed mode/network policy. Arbitrary
Playwright code, page evaluation, file access and browser credential/storage
tools are outside this POC. Origin filters alone are not a security boundary.
The actual host POC must pass before designing the native integration.