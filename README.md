# fathom

A terminal harness for DeepSeek models, written in C.

```
meson setup build
meson compile -C build
./build/fathom
```

Test with `meson test -C build`. For sanitizers, set up a second build dir with
`-Db_sanitize=address,undefined`.
