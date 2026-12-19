# Using dsk

## Options

```
dsk [options] [-p prompt]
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
| `/new` (or `/clear`) | Start a fresh conversation. |
| `/resume` | Pick up an earlier conversation from this folder. |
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

## Mouse and clipboard

- The wheel scrolls the conversation.
- Drag to select; letting go copies. Double-click copies a word, triple-click a line.
  Copies leave out gutters and markers, and keep code's indentation.
- `⌘C` or `⌃C` copies a selection again.
- On a Mac dsk copies with `pbcopy`, on Linux with `wl-copy`, `xclip` or `xsel`. Over
  SSH it asks the terminal to (OSC 52).

## Sessions

Conversations are saved as you go, one file per conversation, under
`~/.local/share/dsk/sessions/`, grouped by folder. `dsk -c` and `/resume` pick them up.

## Environment

| Variable | |
|---|---|
| `DEEPSEEK_API_KEY` | Your API key. Required. |
| `DEEPSEEK_BASE_URL` | Another endpoint for the DeepSeek API. |
| `DSK_MODEL` | The model to start with. |
| `DSK_HOME` | Where sessions are kept, instead of `$XDG_DATA_HOME/dsk` or `~/.local/share/dsk`. |
| `DSK_REDUCE_MOTION` | Set to anything for a calmer screen, without the background pulse. |
