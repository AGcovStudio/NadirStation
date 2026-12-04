# Interface languages

Every string the operator can see is translated where it is built, and the translations live in
`lang/<code>.json`. There is no reflection and no walk over the widget tree: a label that should be
translated says so at the line that creates it.

```cpp
auto* title = new QLabel(nadir::tr_("Settings"));
statusBar()->showMessage(nadir::tr_("Pluto IP saved."), 7000);
```

`tr_()` takes the UTF-8 literal, looks it up in the current language file and returns the
translation, or the source text when there is no entry. The English text is the key, so a source
file stays readable and a half-finished translation degrades to English instead of breaking.

`nadir::tr(const QString&)` is the same lookup for text that is already a QString: a plugin's display
name, a product title read from a file. `tr_()` is for literals, `tr()` for values.

Plugin display names are declared where the plugin registers, which happens before any page exists,
so they are marked `NADIR_TEXT("...")` instead of translated there. The marker is an identity macro:
the page calls `nadir::tr(info.name)` when it shows the name, and the extractor treats the marked
string as interface text, so it lands in the language file like any label.

```cpp
{QStringLiteral("costas.bpsk"), NADIR_TEXT("BPSK Costas loop"), NADIR_TEXT("decision-directed carrier"), ...}
```

## Files

| File | Purpose |
|---|---|
| `lang/en.json` | The list of strings, generated from the source. Values stay empty unless the English itself is being reworded. |
| `lang/zh_CN.json` | Simplified Chinese. |
| `lang/*.json` | One file per language; `$meta.name` is what the selector shows, written in that language. |

```json
{
  "$meta": { "code": "zh_CN", "name": "简体中文", "version": 1 },
  "strings": {
    "Settings": "设置",
    "Save decoded frames (CADU or native format)": "保存解码帧（CADU 或原始格式）"
  }
}
```

Keys must match the source text exactly, including punctuation and `…`. A literal split over
several lines is joined first, exactly as the compiler joins it, so the key is the string the
program looks up and not its first fragment.

The extractor keeps `en.json` in step and drops entries whose string no longer exists:

```sh
python3 tools/extract_strings.py           # rewrite lang/en.json from the source
python3 tools/extract_strings.py --check   # list strings with no entry, or no translation
```

`--check` is also a test (`i18n.coverage`): it fails when a `tr_()`/`NADIR_TEXT()` literal has no
entry, or when a language file does not translate one. A new button without a translation therefore
fails the build instead of being noticed on a half-Chinese page.

## Which strings are wrapped

Interface text only: labels, buttons, tabs, menu items, window titles, table headers, tooltips,
placeholders and the dialogs the operator reads.

Not wrapped, on purpose: object names, settings keys (a translated key would lose the setting on a
language change), file names, regular expressions, and anything a page composes from numbers at run
time — a rate, a path, `"1 min"` in a countdown. Those are formatted, not written.

Most log lines and diagnostics stay English so a bug report is searchable; the ones a page shows
verbatim to the operator (the decoder's own status lines) carry `tr_()` like any label. The chain
description under Settings comes from `resources/satellites.json` and is data like any other field
there; translating it means editing that file.

## Changing the language

Settings → Interface language. Text is fixed when a page is built, which is what keeps it in the
source and out of a reflection pass, so the change takes effect when NADIR Station restarts; the
dialog offers to restart immediately. The choice is stored under `ui/language`.

Adding a language: copy `zh_CN.json`, change `$meta`, drop the file into `lang/`, and it appears in
the selector — no rebuild, because the folder is read at start-up.

## Layout

German and Chinese are wider than English. The pages use layouts rather than fixed geometry, so a
longer label reflows; the two places worth checking after a translation are the top bar, whose
selectors have a fixed height, and the cards that put a label and a value side by side.
