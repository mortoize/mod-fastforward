<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/branding/logo-dark.png">
  <img src="docs/branding/logo-light.png" alt="Mortoize FastForward" width="720">
</picture>

# FastForward

**Durable character preparation, talents, equipment and travel.**

[![WotLK](https://img.shields.io/badge/WotLK-3.3.5a-d7b56d)](docs/README.md)
[![Release](https://img.shields.io/github/v/release/mortoize/mod-fastforward?include_prereleases&label=release)](https://github.com/mortoize/mod-fastforward/releases)
[![Issues](https://img.shields.io/github/issues/mortoize/mod-fastforward)](https://github.com/mortoize/mod-fastforward/issues)
[![Support](https://img.shields.io/badge/Buy_Me_a_Coffee-support-76b8e7)](https://buymeacoffee.com/mortoize)

[Documentation](docs/README.md) · [Releases](https://github.com/mortoize/mod-fastforward/releases) · [Changelog](CHANGELOG.md) · [Support](SUPPORT.md)

</div>

## Features

- Prepare existing characters or reserve first-login progression.
- Frozen talent, gear and travel plans with durable jobs and recoverable receipts.

## Quick start

Use the paired source set from **mortoize/wotlk-deployment**. Review the current guide and configuration before enabling the component.

[PREPARATION.md](docs/PREPARATION.md) · [ACCEPTANCE.md](docs/ACCEPTANCE.md)

The supported complete build targets Linux/amd64 and original WoW 3.3.5a. Module availability in the binary
and runtime enablement are separate; review each component's configuration and migration guide.

## Maintenance and validation

Independently maintained by **Mortoize**. [Maintenance policy](MAINTENANCE.md) defines own-base integration,
upstream tracking and the complete Deployment verification gate. Upstream PRs are forbidden.
Release status and acceptance limits are recorded with each version. The release badge reports GitHub metadata,
not an unexecuted CI or game-client test. [Contributing](CONTRIBUTING.md) explains the checks.

<details>
<summary>For developers</summary>

Native sources and existing tests remain in their component directories. Shared policy/artwork checks run with
`python3 scripts/check_repository.py`. Full companion compilation and Docker validation run through WotLK Deployment.
See [documentation](docs/README.md), [changelog](CHANGELOG.md) and [visual identity](docs/branding/README.md).

</details>

## Credits and support

Derived from [archaicprose/mod-fastforward](https://github.com/archaicprose/mod-fastforward); its authors and earlier project lineage retain their credits. See [credits](CREDITS.md) and the original licence files in this repository.
Report reproducible problems through [own Issues](https://github.com/mortoize/mod-fastforward/issues); follow [security reporting](SECURITY.md) for sensitive data.
[Buy Me a Coffee](https://buymeacoffee.com/mortoize) supports development; donations are optional.
