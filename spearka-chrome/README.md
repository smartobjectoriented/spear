# SPEARKA Chrome

SPEARKA drives the user's own Chrome through the SPEARKA Chrome extension, an
extension derived from Microsoft Playwright's (Apache-2.0). The Playwright MCP
server, Node and the controller run in the SPEARKA image; nothing is installed
on the host but the extension.

The user's guide (installing the extension, pairing and approval, what the
user sees, the tools, limits, security boundary, troubleshooting) is the
manual's chapter *SPEARKA Chrome (Browser)*: `doc/source/harness/browser.rst`.

## Layout

- `playwright/vendor.sh` imports the pinned Playwright source (v1.66.0,
  commit 3c14ce782706e0a5c474a7034e5eafbd4fe0b7a4) into
  `src/client/browser/playwright/`. Maintainers run it once, review and
  commit the tree; it is upstream code and SPEARKA's changes are not made there.
- `playwright/prepare_embedded.py` and `playwright/overlay/` hold SPEARKA's
  changes. The `browser-build` stage of `docker/Dockerfile.harness` applies
  them to a copy of the vendored tree, builds playwright-core and the
  extension, and the `code` stage installs both, with Node, under
  `/run/spearka-browser` in every image.
- `playwright/controller.py` is the controller `spearka-chat` starts over
  stdio; it runs `playwright-core mcp --extension` and serves it through
  the allowlist of `host/gateway.py`, installed as `/run/spearka-browser/filter.py`.
- `playwright/show_pairing.py` answers the pairing host's requests and shows
  a pending pairing address on an operator terminal (manual pairing).
- `host/native_messaging.py` is the temporary `ch.spearka.chrome` native
  messaging host the `spearka` launcher registers for automatic pairing.
- `extension/upstream.json` carries the public key that fixes the extension
  ID, `iphfnodckehefkbbogbehalibopiehml`.
- `tests/` holds the offline checks:
  `cd spearka-chrome && python3 -m unittest discover -s tests -t .`
