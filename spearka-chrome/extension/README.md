# SPEARKA Chrome extension

Derived from Microsoft Playwright's Apache-2.0 licensed `packages/extension`.
It is built in the image from the vendored Playwright source
(`src/client/browser/playwright/`) by the `browser-build` stage of
`docker/Dockerfile.harness`, which applies
`spearka-chrome/playwright/prepare_embedded.py`: SPEARKA's name, the public key
of `upstream.json` (which fixes the ID `iphfnodckehefkbbogbehalibopiehml`),
the extra permissions, the pairing flow and the `SPEARKA.*` commands. The
build keeps Playwright's LICENSE and NOTICE beside it. No private signing key
is shipped.

The `spearka` launcher copies the built extension to
`~/.local/share/spearka-chrome/extension`; load it unpacked from there
(`doc/source/harness/browser.rst`). Do not load the upstream Playwright
extension in its place.
