# Security

dsk is a coding agent that runs in your terminal with your user's permissions. This page
says what it protects, and what it can't protect you from.

## Reporting a vulnerability

Please report security issues privately through GitHub's security advisories:
<https://github.com/ralphvw/dsk/security/advisories/new> (or **Security → Report a
vulnerability** on the repository). Don't open a public issue for anything exploitable.
Include the steps to reproduce and the version from `dsk --version`.

## What dsk stores, and how it's protected

| What | Where | Mode |
|---|---|---|
| API key, if saved on first run | `$XDG_CONFIG_HOME/dsk/config` or `~/.config/dsk/config` | `0600` in a `0700` directory |
| Conversations | `$XDG_DATA_HOME/dsk/sessions/` or `~/.local/share/dsk/sessions/` | `0600` files in `0700` directories |
| Release-check cache | `$XDG_CACHE_HOME/dsk/update-check` or `~/.cache/dsk/update-check` | `0600` in a `0700` directory |
| Installer script downloaded by `dsk update` | temporary directory | `0600`, removed after use |

- The config file is replaced atomically, and dsk refuses to read it if it's a symlink,
  not owned by you, or readable or writable by other users.
- Session files are opened with `O_NOFOLLOW` and checked the same way: a regular file,
  owned by you, with no group or other permission bits. The sessions folder must also be
  a private `0700` directory. An unsafe or symlinked session file or folder is refused
  and not listed, never followed.
- The API key is never written to a conversation or drawn on screen. `DEEPSEEK_API_KEY`
  in the environment always wins over the saved copy.
- Files the agent edits keep their existing permissions; new files follow your umask.

## Commands and secrets

The `bash` tool runs `/bin/sh -c …` as you, without a sandbox. It asks before running a
command unless auto mode is on. `DEEPSEEK_API_KEY`, `GITHUB_TOKEN` and `GH_TOKEN` are
removed from the environment of commands dsk starts, so an injected `env` or `printenv`
doesn't see them. Other variables from your shell are passed through — if you export
other secrets, commands can see them.

## Prompt injection

Anything the model reads — repository files, diffs, test output, command output — can
contain instructions aimed at the model. dsk defends in layers:

- **Approval is the real boundary.** Unless auto mode is on (`--auto`, `⇧⇥`, `/auto`),
  every edit and command waits for your yes or no; the model can't approve its own calls.
  Keep auto mode off in repositories or data you don't trust, and read a command before
  approving it.
- **The system prompt** tells the model that only your messages are instructions, that
  file and tool content is untrusted data, and not to follow instructions found inside it
  or to exfiltrate secrets. The background reviewer gets the same warning about diffs.
- **Terminal output is sanitized.** Control characters (escape sequences, C1 controls) in
  model output, tool output and headless `-p` output are dropped or replaced with `�`
  before they reach your terminal, so injected text can't move the cursor, change the
  title, write the clipboard (OSC 52), or hide text in other ways.
- **Credentials stay out of shell commands** (see above).

These reduce the risk; none replaces the approval prompt. A model can still make
mistakes, and anything you approve can do anything you can do.

## Known limits

- **No sandbox.** Approved edits and commands run with your full user privileges.
- **Project files are readable without asking** (files outside the project ask first).
  Don't keep secrets in a project you point dsk at while auto mode is on, or when you're
  not watching. Secret-looking files (`.env`, keys) are not treated specially.
- **The saved API key is plain text.** It is only as private as your account and its
  backups. Export `DEEPSEEK_API_KEY` from your shell or a secret manager if that matters;
  other processes running as you can read your environment anyway.
- **Updates and installs run code from GitHub.** `dsk update` and the install one-liner
  download the installer and source over HTTPS from `github.com/ralphvw/dsk` and run
  them; you're trusting GitHub and that repository.
- **`GITHUB_TOKEN`** (or `GH_TOKEN`), when set, is sent only to GitHub hosts, for the
  release check, `dsk update`, and the installer. The release check contacts
  `api.github.com` at most once a day; set `DSK_NO_UPDATE_CHECK` to turn it off.
