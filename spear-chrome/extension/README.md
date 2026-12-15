# SPEAR Chrome extension

Derived from Microsoft Playwright's Apache-2.0 licensed `packages/extension`.
The upstream revision, extension version, paired npm versions and our
distinct public extension key are in upstream.json. The upstream publish
workflow is linked there. No private signing key is shipped.

The installer builds upstream at that exact revision, copies its extension
distribution, preserves LICENSE and NOTICE and rebrands the manifest and
extension titles. The public manifest key fixes the unpacked extension ID.
The paired server is adapted to discover that ID, not the official extension.
No changes to CDP, the selection/approval mechanism, or the extension protocol.
Do not load the upstream extension as a substitute for SPEAR Chrome.

Build artifacts and the temporary upstream checkout are not committed.