# Fork validation

The fork's `Playerbots companion build` workflow checks out the exact FastForward
candidate and the public companion commits in `ci/sources.lock.json`. The core
is **mortoize/azerothcore-wotlk**, derived from the Playerbot branch, with the
deferred mail, transaction and talent-reset hooks required by this module.
Playerbots, Dungeon Master and Character Services are checked out at exact
40-character commit IDs. No deployment-repository credential is needed.

The upstream AzerothCore reusable module workflow cannot select a different
core repository/ref: its inputs are only `module_repo`, `module_branch`,
`module_path` and `module_data`, and its core checkout is hardcoded to vanilla
`azerothcore/azerothcore-wotlk@master`. It has therefore been replaced here.
Source: [upstream reusable workflow](https://github.com/azerothcore/reusable-workflows/blob/main/.github/workflows/core_build_modules.yml).
Playerbots' own module workflow uses its Playerbot core, but does not select our
companion hooks, so it is not an adequate replacement by itself.

The self-contained workflow runs on master/main and the implementation branch,
and can also be dispatched manually. It uses Ubuntu26.04, Clang, static modules,
`BUILD_TESTING=ON`, and the same CMake/CTest targets as the local integrated
Docker build. Package installation affects only the ephemeral GitHub runner.
It builds the server and all registered tests, runs CTest, and checks the actual
GoogleTest XML to require every expected FastForward case exactly once, with
`status=run`, `result=completed` and no skip, failure or error node. Source pins
and test reports are retained as artifacts. A missing
or unpublished dependency commit fails the checkout; it does not fall back to
a branch or a different core.

This is a companion-module compile/unit-test check. It does not claim that
database migrations, loaded DBC profile audits, mail fault injection or a client
playthrough ran on GitHub. Those are gates of the isolated local validation
pipeline. The complete deployment image also includes Instance Tools, Mount
Requirements and Treasure, and is built separately from the deployment
repository's `sources.lock.json` and Dockerfile. This public module workflow
neither publishes an image nor touches the Monster stack.

When a companion changes, first publish its reviewed commit, update the exact
pin here, and rerun this workflow. The deployment lock is maintained separately
after the full selected-module image and runtime validation. A green build for
an older dependency set is not evidence for a new set of pins.
