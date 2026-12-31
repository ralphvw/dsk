# Contributing to dsk

Issues and pull requests are welcome. If you spot some slop, fix it; if you'd rather go your own way, fork it and improve your own version.

## Rules

- **PRs must be super small.** One change per PR; a few dozen lines is ideal, a few hundred is too much. Bigger changes get split up.
- **Break the work down.** If a fix needs more than one small PR, open an issue that lists the steps, each one a separate PR someone can pick up. Open an issue before starting anything non-trivial so the slice can be agreed first.
- **AI agents:** keep the diff minimal and match the surrounding style. Don't litter the code with unnecessary comments — no restating what the code does, no step-by-step narration, no boilerplate or docstrings nobody asked for. Comment only the non-obvious.
- **No drive-by changes.** Don't mix in refactors, reformatting or unrelated fixes.

Using an AI agent? Point it at [AGENTS.md](AGENTS.md).

## Building and testing

```
./install.sh                              # builds build-release and installs to ~/.local/bin
meson setup build && meson compile -C build
meson test -C build
```

It needs a C compiler, `libcurl` headers, meson, ninja and python3 (for the end-to-end and docs tests). CI runs the suite on Linux and macOS; see `.github/workflows/tests.yml` for the exact packages.

For sanitizers, set up a second build directory:

```
meson setup build-asan -Db_sanitize=address,undefined
```

The docs test checks that every option, command and environment variable is written down, so update [docs/usage.md](docs/usage.md) when you add or rename one.

## The splash GIF

`docs/splash.gif` is recorded from the real binary's opening animation. After changing the splash or the theme, rebuild and regenerate it:

```
./install.sh
uv run --with pillow --with pyte tools/splash_gif.py docs/splash.gif
```

## Releasing

Versions follow semver and live in one place: `version:` in `meson.build`. `dsk --version` prints it.

To cut a release, bump that version, commit it, then tag the commit and push the tag:

```
git tag -a v0.2.0 -m "v0.2.0"
git push --tags
```

The `release` workflow checks that the tag matches `meson.build`, runs the tests and publishes a GitHub release. Users update by rerunning the install one-liner or with `dsk update`, which install the latest release tag; `DSK_REF=main` installs the development branch.
