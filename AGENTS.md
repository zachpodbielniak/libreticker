# libreticker — Project Instructions

libreticker tracks stocks, funds, options and futures, their dividends and fundamentals, brokerage accounts and portfolios, and compares investment strategies. The logic lives in the GLib/GObject C library `libticker-1.0` (`src/`, namespace `Ticker`/`ticker_`/`TICKER_`, GIR `Ticker-1.0`); the CLI (`clients/cli/`, `libreticker`), TUI (`clients/tui/`, `libreticker-tui`), GTK 4 client (`clients/gtk/`, `libreticker-gtk`), MCP server (`clients/mcp/`, `libreticker-mcp`) and daemon (`clients/daemon/`, `libretickerd`, D-Bus `org.libreticker.Ticker1`) are thin shells over its command system. Docs are org-mode under `docs/` (start at `docs/00_index.org`).

## Build

```bash
make                    # library + every client the installed deps allow
make DEBUG=1            # debug build (build/debug/)
make SANITIZE=1 tests   # AddressSanitizer + UBSan
make tests              # build and run the hermetic test suite
make GIR=1 gir          # Ticker-1.0.gir / .typelib
make screenshots        # every GTK page (drawn headless) and TUI page (as text) into build/<type>/screenshots/
make show-config        # what the configuration selected
make list-packages      # Fedora build packages
```

## Code Style

- C standard: `-std=gnu89`, GCC only; zero warnings in every target. Fix code, never flags.
- Comments: `/* */` only — never `//`. SPDX `AGPL-3.0-or-later` header in every file.
- Indentation: TAB (4-space width)
- Naming: `TickerPascalCase` types, `ticker_snake_case()` functions, `TICKER_UPPER_CASE` macros. Never camelCase.
- Function layout: return type on its own line, one parameter per line, `){` closing the parameter list.
- Memory: `g_autoptr()`, `g_autofree`, `g_steal_pointer()`, `g_clear_object()`.
- Headers: include only `<ticker.h>` — individual headers have `TICKER_INSIDE` guards.
- GObject Introspection: all public API has GTK-Doc comments with transfer/nullable/element-type annotations.
- Money, prices and quantities are `TickerDecimal`/`TickerMoney` (exact); never `gdouble` for amounts.
- Every client action is a `TickerCommand`; clients never carry business rules or write the database.

## Key Files

- `src/ticker.h` — umbrella header (include only this)
- `src/ticker-types.h` — forward declarations
- `src/ticker-error.h` — the `TICKER_ERROR` domain (codes are stable; append only)
- `config.mk` / `rules.mk` / `Makefile` — build configuration, recipes, orchestration
- `deps/` — submodules: libre-query-language, orm-glib, yaml-glib, mcp-glib, ai-glib (built against our mcp-glib/yaml-glib, `HAVE_ONNXRUNTIME=0`)
- `src/chat/` — the AI chat: sessions (`TickerChatStore`), CLI agents (`TickerChatAgent`, ai-glib kept out of public headers), libreticker-mcp self-added with `--allow` from the session's permission
- `docs/dev/architecture.org`, `docs/dev/roadmap.org`

## Testing

- Framework: GLib GTest; one binary per `tests/test-*.c`, logs in `build/<type>/tests/*.log`.
- `make tests` is hermetic: HOME/XDG point into the build tree, no network (`TICKER_TEST_LIVE=0`). Live provider tests skip unless `TICKER_TEST_LIVE=1` (`make test-live`).
- Never open GUI windows on the desktop. Run anything GTK (tests, screenshots, smoke runs) through `tools/headless.sh`, a private headless gowl with its own D-Bus session; `make tests` and `make screenshots` already do. `test-gtk` skips its rendering cases outside it.
- Behaviour changes come with tests (including edge cases) and the matching `docs/` update in the same commit.

## Workflow

- Work happens in a git worktree under `trees/<name>` on its own branch (`git worktree add trees/<name> -b <branch> master`), never in the main checkout.
- Commits follow Conventional Commits (`feat(scope): ...`, `fix`, `docs`, `test`, `refactor`, ...). Do not push unless asked, except that a version bump is always pushed with its tag (see Versioning).
- Never mutate the host system to get a package: report the Fedora package name instead and add it to `docs/dev/building.org`.

## Versioning

The version lives in `config.mk` (`VERSION_MAJOR`, `VERSION_MINOR`, `VERSION_MICRO`) and every release on master carries an annotated tag `v<MAJOR>.<MINOR>.<MICRO>` (e.g. `v0.1.0`) on the commit that sets it. `v0.0.1` is the initial scaffold.

- **Micro** (+1): every change landing on master that changes what is built: bug fixes, patches, small features, options, polish (`fix`, `perf`, small `feat`, `refactor`). Changes that touch only docs, tests or tooling (`docs`, `test`, `ci`, `chore`) do not bump; they ride with the next release.
- **Minor** (+1, micro back to 0): a major feature: a new subsystem, a milestone, or anything that breaks compatibility with earlier versions (config keys, plugin/module API, hook values, GIR API).
- **Major**: never bumped without asking the user first.
- `API_VERSION` (GIR namespace / pkg-config name) and the shared-library soname are separate and not changed by these bumps.

One bump per landing, the highest kind it contains: an integration that merges several branches bumps once (minor if any is a major feature, else micro).

- **Every landing is released at once.** Each landing on master that changes the build bumps micro (or minor), is tagged and pushed immediately; nothing that changes the build waits on master untagged for a later release.
- **Milestones set the minor.** When `docs/dev/roadmap.org` assigns versions to milestones, a milestone's completion bumps the minor to the version the roadmap gives it, micro back to 0. Branches merged before the milestone completes are micros of the previous minor. Tag the milestone right after `make clean all` and `make tests` (and `make gir` when the project generates GIR) pass with zero warnings; long opt-in suites run afterwards, and every fix they need lands as its own tagged and pushed micro.
- **Merging a branch** (the usual case): bump in the merge commit itself, so the tag marks the merge and the branch never carries a version:

  ```bash
  git merge --no-ff --no-commit feat/x     # resolve conflicts if any
  $EDITOR config.mk                        # bump VERSION_MINOR or VERSION_MICRO
  make clean all && make tests             # the targets the change needs
  git commit                               # merge message names the new version
  git tag -a v0.2.0 -m 'v0.2.0'
  git push origin master v0.2.0
  ```

  Fast-forward merges have no commit to hold the bump; use `--no-ff`. A merge that lands only docs/tests may fast-forward and is not tagged.
- **Working directly on master**: bump `config.mk` in the change's own commit (or, for a run of commits, in the last one), then tag that commit and push it with the tag.
- Tag only a commit whose `config.mk` matches the tag, after its build and tests pass; never move or delete a pushed tag; a broken release is fixed by the next micro.
