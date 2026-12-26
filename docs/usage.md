# Using dsk

## Options

```
dsk [options] [-p prompt]
dsk update
```

| Option | |
|---|---|
| `-p`, `--print PROMPT` | Answer once and exit. `-` reads the prompt from stdin, as does piping into dsk. |
| `-c`, `--continue` | Carry on the latest conversation in this folder. |
| `-r`, `--resume [ID]` | Carry on an earlier one: pick from a list, or give its id (or the start of it). |
| `-m`, `--model NAME` | `deepseek-flash` (default) or `deepseek-v4-pro`. |
| `--effort LEVEL` | Reasoning effort: `low`, `high` or `max`. |
| `--no-think` | Answer without thinking first. |
| `-y`, `--yes`, `--auto` | Auto mode: edits and commands run without asking. |
| `-v`, `--verbose` | With `-p`: thinking and token usage on stderr. |
| `--keys` | Show how key presses decode, for debugging a terminal. |
| `--version` | Print the version. |
| `-h`, `--help` | Print the options. |

## Commands

Type `/` in dsk for a list; `⇥` completes, `⏎` runs.

| Command | |
|---|---|
| `/help` | Keys and commands. |
| `/tip` | A random tip for using dsk. |
| `/new` (or `/clear`) | Start a fresh conversation in a new session. |
| `/resume` | Pick up an earlier conversation from this folder, in a new session unless it's already open. |
| `/sessions` | Pick from the open sessions. |
| `/close` | Close the current session. |
| `/compact [focus]` | Summarize the conversation to free up context, keeping what `focus` names. dsk also does this by itself when the context is nearly full. |
| `/review [base]` | Start a read-only background review of committed changes in `base...HEAD` (default `main`, uncommitted changes aren't included) and add the review to the conversation when it finishes. |
| `/model [name]` | Switch models: pick from a list, or name one. |
| `/auto` | Turn auto mode on or off. |
| `/copy [code]` | Copy the last reply as markdown, or with `code`, its last code block. |
| `/usage` | Fetch the live account balance and show token usage and cost since dsk started (chat, background reviews, and suggestions). |
| `/quit` (or `/exit`) | Leave dsk. |

## Keys

| Key | |
|---|---|
| `⏎` | Send. While dsk is working, queues the message to be added at the next model step. |
| `⇥` | When the input is empty, accept the suggested prompt; while typing `/`, complete the command. |
| `⌥⏎`, `⇧⏎`, `⌃J` | New line. |
| `esc` | Stop dsk while it works; clear a selection; close a list. |
| `⌃C` | Clear the input, stop dsk, or quit when there's nothing to stop. |
| `⌃D` | Quit, when the input is empty. |
| `⌃O` | New session. |
| `⌥N` `⌥P` | Next, previous session. |
| `⌃T` | Pick a session. |
| `⇧⇥` | Auto mode on or off. |
| `⌃V` | Paste from the clipboard (`⌘V` works too, through the terminal). |
| `PgUp` `PgDn` | Scroll. |
| `⌃L` | Redraw the screen. |
| `⌃Z` | Suspend. |
| `⌃A` `⌃E`, `Home` `End` | Start, end of the input. |
| `⌥←` `⌥→`, `⌥B` `⌥F` | A word left, right. |
| `⌃W`, `⌥⌫` | Delete the word before. |
| `⌃U` `⌃K` | Delete to the start, to the end. |

When dsk asks before an edit or a command: `y` yes, `a` yes and don't ask again for
this kind (where offered), `n` or `esc` no, `↑` `↓` and `⏎` to choose, `⇧⇥` to switch to auto mode.

The session keys can be changed in the [config file](#api-key):

```
key_new=ctrl+o
key_next=alt+n
key_prev=alt+p
key_pick=ctrl+t
```

A key is a single character, `space`, `enter`, `tab`, `esc`, the arrows, `home`, `end`,
`pgup`, `pgdn`, `insert`, `delete` or `f1`–`f12`, optionally prefixed with `ctrl+`,
`alt+`, `shift+` or `super+` (for example `ctrl+shift+n`, `alt+p`, `f2`). Set one to
`none` to unbind it.

Inside tmux, keys tmux itself binds (its prefix combinations and `bind -n` keys) are
taken by tmux before dsk ever sees them, so the two can't both react to the same key.
The default next/previous keys use Alt so they don't collide with tmux's usual `C-n`
and `C-p` window bindings; if your tmux config uses `C-t`, pick another `key_pick` in
the config file, or use `/new`, `/sessions` and `/close` instead.

## Tips

`/tip` shows a tip for using dsk. When you've been idle for a few minutes, dsk also
shows one in the status line now and then, using the session keys as you've bound them
in the config file, and skips tips about things you've already used. Set `DSK_NO_TIPS`
to anything to turn the status-line tips off.

## Mouse and clipboard

- The wheel scrolls the conversation.
- Drag to select; letting go copies. Double-click copies a word, triple-click a line.
  Copies leave out gutters and markers, and keep code's indentation.
- `⌘C` or `⌃C` copies a selection again.
- On a Mac dsk copies with `pbcopy`, on Linux with `wl-copy`, `xclip` or `xsel`. Over
  SSH it asks the terminal to (OSC 52).

## API key

The first time you run `dsk` interactively without `DEEPSEEK_API_KEY` set, it asks for
your key. What you type stays hidden (the input shows dots) and the key is saved to
`$XDG_CONFIG_HOME/dsk/config`, or `~/.config/dsk/config`, as a small `NAME=value` file:

```
DEEPSEEK_API_KEY=sk-...
```

The file is private: it is created with mode `0600` inside a `0700` directory, replaced
atomically, and dsk refuses to read it if it is a symlink, owned by someone else, or
accessible to other users. `DEEPSEEK_API_KEY` always takes precedence, so exporting it
keeps the key out of the file entirely; a key entered during a run is only used for that
run if saving it fails. Press `esc` at the prompt to skip it and use the environment
variable instead. The key is never written to a conversation or shown on screen.

Because the file holds a secret in plain text, it is only as private as your account:
anything that can read your home directory or its backups can read the key. If that
matters, leave the file unused and supply `DEEPSEEK_API_KEY` from your shell or a secret
manager. Delete the line (or the file) to forget a saved key.

## Sessions

Conversations are saved as you go, one file per conversation, under
`~/.local/share/dsk/sessions/`, grouped by folder. `dsk -c` and `/resume` pick them up.

Several conversations can be open at once in the same window, like tmux windows. `/new`
opens a fresh one and `/resume` opens an earlier one (or switches to it if it's already
open). `⌥N` and `⌥P` cycle through them, `⌃T` or `/sessions` picks one, and `/close` closes
the current session. Each session keeps its own draft, model, scrollback and background
work, and the status line shows the open ones (`2*` is the current session, `•` a session
that is working); switching sessions keeps the others running.

## Updating

dsk checks GitHub for a newer release at most once a day. When there is one, the status
line shows `dsk update → vX.Y.Z` on launch, until you send your first message. Set
`DSK_NO_UPDATE_CHECK` to anything to skip the check.

`dsk update` checks the latest release and reruns the install script into the same prefix,
so the binary has to live at `PREFIX/bin/dsk` (in a checkout, use `./install.sh`). To stay
on the latest release tag, or install an older one, use the install script with
`DSK_REF=vX.Y.Z`. `dsk --version` prints the installed version.

Since the repository may be private, or GitHub's anonymous API is rate-limited, set
`GITHUB_TOKEN` (or `GH_TOKEN`) so the check and the update can reach GitHub.

## Security

See [SECURITY.md](../SECURITY.md) for the full threat model and how to report a problem.

- The saved API key, conversations and update cache are private (`0600` files in `0700`
  directories). dsk refuses session files and folders that are symlinks, owned by someone
  else, or accessible to other users.
- `bash` commands run with your privileges; dsk asks before edits and commands unless
  auto mode is on, and strips `DEEPSEEK_API_KEY`, `GITHUB_TOKEN` and `GH_TOKEN` from
  their environment.
- File contents, diffs and tool output are treated as untrusted data, not instructions.
  Terminal control characters in model and tool output are sanitized before reaching
  your terminal. Prompt injection is still possible: approval prompts, and keeping auto
  mode off on untrusted code, are the real boundary.

## Environment

| Variable | |
|---|---|
| `DEEPSEEK_API_KEY` | Your API key. If unset, dsk asks on first run and saves it in the config file. |
| `DEEPSEEK_BASE_URL` | Another endpoint for the DeepSeek API. |
| `DSK_MODEL` | The model to start with. |
| `DSK_HOME` | Where sessions are kept, instead of `$XDG_DATA_HOME/dsk` or `~/.local/share/dsk`. |
| `XDG_CONFIG_HOME` | Where the config file (`dsk/config`) is kept, instead of `~/.config`. |
| `DSK_REDUCE_MOTION` | Set to anything for a calmer screen, without the background pulse. |
| `DSK_NO_TIPS` | Set to anything to skip the status-line tips. |
| `DSK_NO_UPDATE_CHECK` | Set to anything to skip the release check and its status-line reminder. |
| `GITHUB_TOKEN` | Optional GitHub token for the release check and `dsk update` (also `GH_TOKEN`). |
