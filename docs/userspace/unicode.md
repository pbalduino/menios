# Unicode on the meniOS console

The default PS/2 layout is US. Press **Ctrl+Left Alt+F2** to select
US-International and **Ctrl+Left Alt+F1** to restore US. A layout change
clears pending dead keys and Compose input.

| Input | Result |
|---|---|
| Apostrophe followed by E | é (É with Shift+E) |
| Tilde followed by N | ñ |
| Double quote followed by U | ü |
| Grave or circumflex followed by A | à or â |
| Dead key followed by Space | The accent key itself |
| Menu (Compose), A, E | æ |
| Menu (Compose), S, S | ß |
| Hold Left Alt, type 8364 on the numeric keypad, release Alt | € |

Examples in the table use lowercase letters unless Shift is held. Compose
also supports oe, AE, OE, o/, <<, >> and accent-letter pairs. Unknown pairs
emit both characters. Alt-keypad accepts decimal Unicode scalars above zero.
Applications get complete UTF-8 sequences on stdin and on the translated
keyboard device. The raw key event ABI continues to report the physical key
and its single-byte ASCII translation.

## Display

The console loads bitmap tables compiled from the three bundled Terminus
8×16 faces. Printable ASCII has a direct lookup. Other scalars use a sorted
index into shared, read-only bitmap data. ANSI bold selects the bold face.
A clean kernel build with `EXTRA_CFLAGS=-DMENIOS_CONSOLE_FONT_SCALE=2`
draws 16×32 cells. Integer scales 1 through 4 are supported.

The console retains a partial UTF-8 sequence across writes. A malformed
sequence displays U+FFFD. Unsupported characters also display U+FFFD with
the original character's cell width. Wide characters occupy two columns.
A combining mark can compose with the preceding cell when the pair has a
single precomposed scalar. Uncomposable marks and complex emoji sequences
have limited presentation. Text is displayed in logical order. Full
bidirectional layout and script shaping remain future work.

## Reproducing the checks

```sh
make test-unicode
make test-unicode-coverage
make build unicode-check-payload
python3 scripts/qemu_iso_validation.py --unicode
python3 scripts/qemu_shell_validation.py --unicode-only
```

The console suite checks actual framebuffer pixels, cursor positions, key
translation, font fallback, and canonical comparisons. The ISO test runs
wide I/O, ext2 filename operations and the benchmark in the guest. The
shell test injects physical PS/2 key sequences and checks the bytes written
by a command entered at the prompt. The regular FAT32 host suite checks
split surrogate pairs and damaged LFN chains on a disposable FAT volume.

On Linux, run the official normalization vectors against the same library
compiled for the host.

```sh
gcc -O2 -shared -fPIC -fno-builtin -DMENIOS_HOST_TEST -Iinclude \
    src/libc/{unicode,utf8proc,string,errno}.c -o /tmp/menios-unicode.so
curl -fLo /tmp/NormalizationTest.txt https://www.unicode.org/Public/17.0.0/ucd/NormalizationTest.txt
python3 scripts/unicode_conformance.py /tmp/menios-unicode.so /tmp/NormalizationTest.txt
```

The [libc dependency diagram](../diagrams/issue_dependencies_libc.png) connects the codec, fonts, framebuffer, keyboard, filenames, normalization and locales to the regression suite (#134).

## Component coverage and interactive examples

The Filesystems CI job runs gcov against the host fixtures and requires more than 90% executable line coverage **for each component**. For files shared with unrelated facilities, the gate selects the UTF-8 codec, framebuffer cell operations and FAT long-name and short-alias routines by function name. The guest test separately exercises the real stdio backend and formatter. [Coverage definitions](../../scripts/unicode_coverage.py)

| Component | Covered / measured lines |
|---|---:|
| UTF-8 codec | 45 / 45 |
| Framebuffer cell operations | 55 / 60 |
| Terminus font lookup | 11 / 11 |
| Keyboard text translation | 49 / 50 |
| Multibyte conversions | 84 / 84 |
| Wide stream adapters | 86 / 86 |
| FAT long names and short aliases | 85 / 85 |
| Unicode normalization and processing wrappers | 78 / 78 |
| Locale selection | 124 / 132 |
| Collation | 62 / 63 |

Run `unicode-demo` to display multilingual text, or `unicode-demo ação` to inspect the normalized scalars and their display widths. In Mosh, select the international layout, type an accented filename in `echo café > /home/café`, and use `ls /home` and `cat /home/café` to verify the stored spelling and contents. The guest benchmark times 1,000 canonical caseless comparisons with a monotonic clock. CI allows one second per batch to detect large regressions across QEMU runners.
