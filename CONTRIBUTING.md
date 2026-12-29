# Contributing

Bug reports with a `log.txt` are worth as much as code: this app meets every microphone, graphics card and text box there is.

**What gets typed** is decided in `core/`, in plain Blood with no Windows in it. Any machine can run its tests:

```sh
blood pkg fetch
blood test core
```

A wrong cleanup, a missed spoken command, a name that isn't corrected: add the sentence to `core/words_tests.blood`, then fix it.

**Windows itself** lives in one C file per program, `app/native/ld_win.c` and `gui/native/ld_gui.c`. No product decisions belong there.

Keep pull requests to one change. New settings need a good reason: a better default beats a switch.
