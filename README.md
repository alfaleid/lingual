<p align="center">
  <picture>
    <source media="(prefers-reduced-motion: reduce)" srcset="assets/hero-still.svg">
    <img src="assets/hero.svg" width="100%" alt="Lingual. Hold a key. Talk. It's typed.">
  </picture>
</p>

<p align="center">
  <b>Voice typing for Windows that never leaves your PC.</b><br>
  Hold <kbd>Ctrl</kbd> <kbd>Space</kbd> in any program, say it, let go. Clean text lands at your cursor.
</p>

<p align="center">
  <a href="https://github.com/alfaleid/lingual/releases/latest"><img src="assets/download.svg" height="52" alt="Download for Windows"></a>
</p>

<p align="center">
  <sub>Windows 10 and 11 &nbsp;·&nbsp; Free, source available &nbsp;·&nbsp; No account &nbsp;·&nbsp; Written in <a href="https://github.com/anomalyco/blood">Blood</a></sub>
</p>

<br>

<p align="center"><img src="assets/demo.webp" width="100%" alt="Three dictations. The um is dropped, French gets a line break by voice, and 'scratch that' removes a sentence."></p>

<br>

## Why Lingual

**It's quick.** About 0.4 seconds from letting go of the key to text on screen.<sup>1</sup> You can start the next sentence while the last one is still being written.

**It's private.** The speech model runs on your own graphics card or processor. No account, no server, no telemetry. Sound is thrown away once it's text; only if a dictation fails is the recording kept, so you lose nothing. The internet is used once, to download the model.

**It writes what you meant.** Hesitations go. "Scratch that" takes it back. Names come out the way you spell them, accents included.

**It fits in.** Your clipboard is given back afterwards. Slack can press Enter for you while Word doesn't. A phrase like "my signature" types the whole thing.

<sub>1. Median of 11 real dictations, 2 to 10 seconds long, with Cohere 2 Nano on an RTX 3060. Without a graphics card, expect to wait longer.</sub>

<br>

<p align="center"><img src="assets/app.webp" width="100%" alt="The Lingual window while it listens, with a live waveform"></p>

## Start

1. Download the zip from [Releases](https://github.com/alfaleid/lingual/releases/latest) and unpack it where you want to keep it.
2. Run `Lingual.exe`. Windows may warn you, because the program isn't signed yet: **More info**, then **Run anyway**.
3. Press **Download** once for the speech model (528 MB).

Then hold <kbd>Ctrl</kbd> <kbd>Space</kbd> and talk. Prefer not to hold? Tap to start, tap to finish. <kbd>Esc</kbd> throws it away.

## Things to say

Pause a moment before and after. English and French both work.

| Say | Or | You get |
|:--|:--|:--|
| New line | Nouvelle ligne | a line break |
| New paragraph | Nouveau paragraphe | an empty line |
| Scratch that | Efface ça | everything so far, gone |
| Press enter | Appuie sur entrée | sent |

<br>

<p align="center"><img src="assets/pages.webp" width="100%" alt="The Models page in light mode and the Words page in dark mode"></p>

## Pick a voice model

Switch whenever you like. Every download is checked against its published hash.

| Model | Languages | Mistakes, English | Mistakes, French | Size |
|:--|:--|--:|--:|--:|
| **Cohere 2 Nano** (default) | 14 | 4.1 in 100 | 4.9 in 100 | 528 MB |
| Cohere 2 | 14 | 3.3 in 100 | 3.7 in 100 | 2.3 GB |
| Parakeet Ultra | 25 | 4.3 in 100 | 4.7 in 100 | 740 MB |
| Parakeet v3 | 25 | 4.8 in 100 | 5.3 in 100 | 740 MB |
| Parakeet Unified | English | 4.0 in 100 | | 731 MB |
| Whisper Large v3 Turbo | 100 | 4.4 in 100 | 5.5 in 100 | 886 MB |

<sub>Accuracy figures are from [Handy](https://github.com/cjpais/Handy)'s published benchmark (FLEURS, Q8).</sub>

## Next to Handy

[Handy](https://github.com/cjpais/Handy) is excellent, and the reason Lingual exists. Choose by what you need. Compared with Handy 0.10.3, December 2026:

| | Lingual | Handy |
|:--|:-:|:-:|
| Runs offline, on your graphics card | ✓ | ✓ |
| Hold or tap, custom words, history | ✓ | ✓ |
| Spoken commands ("scratch that") | ✓ | |
| Snippets by voice | ✓ | |
| Different settings per program | ✓ | |
| Search in history | ✓ | |
| Corrects words with accents (Québec) | ✓ | |
| AI rewriting, live text while you talk | | ✓ |
| macOS and Linux | | ✓ |
| More than 80 models | | ✓ |

## Where it stands

Lingual is new. It has been used for real on one PC (Windows 10, RTX 3060) and tested in an emulator, so your setup may find something ours didn't. [Tell us](https://github.com/alfaleid/lingual/issues/new/choose): the log holds timings and errors, never what you said.

**Next**
- [ ] Names spelled the way they appear on your screen
- [ ] Text that fits the cursor: no capital in the middle of a sentence
- [ ] Live text while you speak
- [ ] A signed installer with updates

## Under the hood

Two small programs. `Lingual.exe` (1.2 MB) does the work; `LingualWindow.exe` (2.6 MB) is only the window, so nothing in it can interrupt a dictation.

```mermaid
flowchart LR
  K[Key held] --> M[Microphone]
  M --> V[Silence filter]
  V --> E[Speech model<br/>on your GPU]
  E --> C[core: words, commands,<br/>snippets, per-program rules]
  C --> P[Text at your cursor]
```

| Folder | What's in it |
|:--|:--|
| [`core/`](core) | Everything that decides what gets typed. Pure [Blood](https://github.com/anomalyco/blood), tested on any machine. |
| [`app/`](app) | The background program: keyboard, microphone, engine, pasting. |
| [`gui/`](gui) | The window, drawn with Blood's own `ui` package on Direct3D 12. |
| [`brand/`](brand) | The logo, and the code that draws and animates it. |
| [`docs/`](docs) | The website. |

```sh
blood pkg fetch && blood test core       # the rules, on any system
tools/linux-cross/build.sh ~/blood       # both programs, cross-built on Linux
```

Your settings are one readable file, `%APPDATA%\Lingual\settings.toml`. Scripts can use `Lingual.exe --toggle`, `--cancel`, and `--file talk.wav`.

## Thanks

[Blood](https://github.com/anomalyco/blood) by Anomaly, [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp) and [Handy](https://github.com/cjpais/Handy), [Silero VAD](https://github.com/snakers4/silero-vad), and the teams behind Cohere Transcribe, Parakeet and Whisper.

## License

[MITNC-1.1](LICENSE): free to use, change, share and sell, for everyone except the AI companies its section 2 describes. It is source-available, not OSI open source. Third-party parts keep their own licenses, in [`licenses/`](licenses).

The name: the lingual artery is the one that feeds the tongue.

<p align="center"><br><img src="brand/mark-animated.svg" width="84" alt=""><br><sub><a href="LICENSE">MITNC-1.1</a> licensed. If Lingual saves you some typing, a star helps others find it.</sub></p>
