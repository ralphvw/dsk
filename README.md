# dsk

A terminal harness for DeepSeek models, written in C.

```
meson setup build
meson compile -C build
export DEEPSEEK_API_KEY=sk-...
./build/dsk              # interactive
./build/dsk -p "hello"   # one-shot, also reads stdin
```

Test with `meson test -C build`. For sanitizers, set up a second build dir with
`-Db_sanitize=address,undefined`.
