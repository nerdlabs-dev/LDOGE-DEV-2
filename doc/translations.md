# Wallet translations

The wallet picks its language from the computer's language at startup. It can
also be chosen under **Settings → Options → Display → User Interface
language** (after a restart), or forced with `lang=ru` in `litedoge.conf` /
`-lang=ru` on the command line.

| Language | File | Status |
|---|---|---|
| English | `src/qt/locale/bitcoin_en.ts` | source language |
| Russian (Русский) | `bitcoin_ru.ts` | complete |
| German (Deutsch) | `bitcoin_de.ts` | complete |
| Spanish (Español) | `bitcoin_es.ts` | complete |
| French (Français) | `bitcoin_fr.ts` | complete |
| Portuguese, Brazil (Português) | `bitcoin_pt_BR.ts` | complete |
| Italian (Italiano) | `bitcoin_it.ts` | complete |
| Dutch (Nederlands) | `bitcoin_nl.ts` | complete |
| Polish (Polski) | `bitcoin_pl.ts` | complete |
| Turkish (Türkçe) | `bitcoin_tr.ts` | complete |
| Ukrainian (Українська) | `bitcoin_uk.ts` | complete |
| Chinese, Simplified (简体中文) | `bitcoin_zh_CN.ts` | complete |

The toolbar's doge-speak page names (Much Receive, Such Explorer, Wow
Website...) are kept as they are in every language; their tooltips are
translated.

Each language keeps the community translations LiteDoge already had. Text
added since (sync status, themes, Peers tab, Stake Report, Interest Estimate,
IRC page...) reuses the FlapX wallet's translations where the English is the
same, and the rest is translated for LiteDoge. Other coins' names left in old
translations (Bitcoin, NovaCoin...) are replaced with LiteDoge. Corrections
from native speakers are welcome: edit the `.ts` file in Qt Linguist (or any
text editor) and send a pull request.

Qt supplies some text itself: the standard dialog buttons (OK, Cancel, Yes,
No...), the Copy/Paste menu in text boxes and the scroll bar menus. The wallet
uses the system's Qt translations when it has them, and otherwise its own
`src/qt/locale/qt_<code>.ts` (built in under `/qttranslations`). That matters
for the static Windows build, which has no Qt translations.

The 53 other languages from older versions are in `src/qt/locale/incomplete/`
(most of them were less than two thirds done, and none had the newer text).
They are not built in; one can come back once it is complete.

## How it fits together

- `.ts` files (XML, one per language) are compiled to `.qm` by `lrelease`
  during the build (`litedoge-qt.pro`), and the `.qm` files are built into the
  wallet through `src/qt/bitcoin.qrc` (prefix `/translations`). A `.qm` that
  isn't listed in `bitcoin.qrc` is not included.
- Text in the GUI is marked with `tr("...")`; text in the core (help, errors,
  splash screen) with `_("...")`, collected into `src/qt/bitcoinstrings.cpp`
  in the `bitcoin-core` context.
- The CI's Linux job checks the translations on every build: it lists how
  many strings each language still lacks. A commit message containing
  `[lupdate]` also prints the refreshed files in the log.

## Updating after the text changes

1. `python3 share/qt/extract_strings_qt.py` (needs `xgettext`) regenerates
   `src/qt/bitcoinstrings.cpp` from the core's current `_("...")` strings.
2. `lupdate -locations relative litedoge-qt.pro` (Qt 5 tools) adds new strings
   to every `.ts` file as unfinished and marks removed ones obsolete.
3. Translate the unfinished strings (Qt Linguist makes this easy), keeping
   placeholders such as `%1`, `%n` and `%s`, and the `&` keyboard shortcuts.

## Adding a language

1. Copy `bitcoin_en.ts` to `bitcoin_<code>.ts`, set `language="<code>"` and
   translate it (or finish one from `incomplete/` and move it back).
2. Add `<file alias="<code>">locale/bitcoin_<code>.qm</file>` to the
   `/translations` section of `src/qt/bitcoin.qrc`.
3. For Qt's own buttons, add `qt_<code>.ts` (from Qt's qttranslations) and list
   it under `/qttranslations`.
