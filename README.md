# dsk

A terminal harness for DeepSeek models, written in C.

```
meson setup build
meson compile -C build
export DEEPSEEK_API_KEY=sk-...
./build/dsk              # interactive
./build/dsk -p "hello"   # one-shot, also reads stdin
./build/dsk -c           # carry on the last conversation here
```

It reads, searches and edits files and runs commands in the current folder,
asking before it changes anything; with `-p`, `-y` lets it go ahead. Type `/`
for commands. Conversations are saved under `~/.local/share/dsk`.

Test with `meson test -C build`. For sanitizers, set up a second build dir with
`-Db_sanitize=address,undefined`.
