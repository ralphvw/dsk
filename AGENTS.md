# AGENTS.md

Guidance for AI agents helping someone contribute to dsk. The human-facing rules are in [CONTRIBUTING.md](CONTRIBUTING.md); the same rules apply to agents.

## Rules

- **PRs must be super small.** One focused change per PR; a few dozen lines is ideal, a few hundred is too much. If the change is bigger, split it.
- **Break the work down for the contributor.** Before writing code, propose a short plan: an issue that lists the steps, each step a separate, mergeable PR. Do one step per PR — don't bundle steps, refactors or drive-by fixes.
- **Keep diffs minimal.** Match the surrounding style. Touch only what the change needs: no drive-by refactoring, reformatting, renames or unrelated fixes. If you spot slop outside the task, note it for the contributor instead of fixing it here.
- **Don't litter the code with comments.** No restating what the code does, no step-by-step narration, no boilerplate headers or docstrings nobody asked for. Comment only what isn't obvious from the code; explain *why*, not *what*.
- **Let the contributor own the PR.** Don't commit, push or open a PR unless they ask. Never commit unrelated changes in the working tree. Summarise what changed, why, and how it was tested so they can review and describe it themselves.
- **Leave releases alone.** Don't bump the version in `meson.build` or create tags unless the contributor asks. Releases are semver tags `vX.Y.Z` that must match `meson.build`.

## Workflow

1. Read the relevant files before changing anything; follow local conventions.
2. Make the smallest change that solves the task.
3. Build and test:
   ```
   meson setup build          # first time only
   meson compile -C build
   meson test -C build
   ```
   Warnings are errors; format touched C files with `clang-format -i`.
4. If you add or rename an option, command or environment variable, document it in [docs/usage.md](docs/usage.md) — the `docs` test enforces this.
5. If you change the splash animation or theme colours, regenerate the README GIF:
   ```
   ./install.sh
   uv run --with pillow --with pyte tools/splash_gif.py docs/splash.gif
   ```
6. Report back briefly: what changed, why, and what you ran to check it.

## The codebase in brief

- C17, built with Meson (`meson.build`); dependencies are libcurl and the vendored code in `third_party/` (don't edit that).
- `src/core/` shared types and buffers, `src/term/` raw terminal I/O, `src/loop/` event loop, `src/ui/` screen, editor and whale, `src/render/` markdown and rich text.
- `src/llm/` DeepSeek client, `src/agent/` tool loop, `src/tools/` file and shell tools, `src/session/` saved conversations, `src/app/` the interactive app, commands and headless mode.
- Tests live in `tests/` (`test_*.c` units, `e2e.py` against a mock API, `docs.py` docs coverage); `build-release/` is used by `./install.sh`.
