# dsk

A terminal harness for DeepSeek models, written in C.

```
meson setup build-release --buildtype=release --prefix ~/.local
meson install -C build-release    # puts dsk in ~/.local/bin
export DEEPSEEK_API_KEY=sk-...
dsk                     # interactive
dsk -p "hello"          # one-shot, also reads stdin
dsk -c                  # carry on the last conversation here
```

After pulling changes, run `meson install -C build-release` again.

It reads, searches and edits files and runs commands in the current folder,
asking before it changes anything. Auto mode (`⇧⇥`, or `--auto`) lets it go
ahead without asking. Type `/` for commands. Conversations are saved under
`~/.local/share/dsk`. Every option, command and key is in
[docs/usage.md](docs/usage.md).

Test with `meson test -C build`. For sanitizers, set up a second build dir with
`-Db_sanitize=address,undefined`.
