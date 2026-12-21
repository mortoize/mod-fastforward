# Independent maintenance

Mortoize maintains this repository on `master`. Work starts on a separate `feature/` or `fix/` branch.
Upstream pull requests are forbidden, without exceptions. Do not write to upstream repositories.
Preserve original authors, licences, commits and the current own functionality when evaluating upstream changes.
Only the maintainer's own repositories receive commits, merges, tags, issues or releases.

WotLK Deployment selects the latest integrated own core and all nine own module versions at release preparation,
freezes their exact commits, verifies the complete build and tests, then creates the Docker images and RC/stable release.
AH Bot Plus is an unchanged external pinned dependency, outside the maintenance scope.
Missing inputs, incompatible sources or failed required checks stop the release; no silent old-version fallback.
Publication and deployment are separate. A source Release does not install software or mutate live data.

Own source releases preserve the accepted version scheme, immutable tags, real source packages, manifests and SHA256.
Fork-origin packages retain date/Mortoize names even after a possible GitHub network migration.
User acceptance and applicable native verification determine RC/stable status. Unit tests do not prove client acceptance.
GitHub Actions availability is a repository setting; the complete integrated build runs in Deployment's local pipeline.

Use the established gold/blue light/dark identity. README describes current behavior; version history belongs in CHANGELOG.
On the maintainer's workstation also read D:/WotLK/DEVELOPMENT_RULES.md.
