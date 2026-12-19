# dsk

A terminal harness for DeepSeek models, written in C.

```
./install.sh            # builds and installs dsk to ~/.local/bin
export DEEPSEEK_API_KEY=sk-...
dsk                     # interactive
dsk -p "hello"          # one-shot, also reads stdin
dsk -c                  # carry on the last conversation here
```

`./install.sh` configures `build-release` the first time, and rebuilds and
reinstalls on later runs. Pass a prefix (`./install.sh /opt/dsk`) or set
`PREFIX` to install elsewhere.

It reads, searches and edits files and runs commands in the current folder,
asking before it changes anything. Auto mode (`⇧⇥`, or `--auto`) lets it go
ahead without asking. Type `/` for commands. Conversations are saved under
`~/.local/share/dsk`. Every option, command and key is in
[docs/usage.md](docs/usage.md).

Test with `meson test -C build`. For sanitizers, set up a second build dir with
`-Db_sanitize=address,undefined`.
