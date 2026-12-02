# Interface languages

Every string the operator can see is looked up in `lang/<code>.json`. The key is the English text
itself, so a source file stays readable and a missing entry simply falls back to English — a
half-translated language is usable, not broken.

## Files

| File | Purpose |
|---|---|
| `lang/en.json` | Base layer. Normally empty: add an entry only to reword the English (a shorter menu label, for instance). |
| `lang/zh_CN.json` | Simplified Chinese. |

A language file:

```json
{
  "$meta": { "code": "zh_CN", "name": "简体中文", "version": 1 },
  "strings": {
    "Settings": "设置",
    "Save decoded frames (CADU or native format)": "保存解码帧（CADU 或原始格式）"
  }
}
```

`name` is what the language selector shows, written in that language. Keep it out of `strings` —
language names are never translated.

Keys must match the interface text exactly, including punctuation, `&` mnemonics and `…`. An entry
that matches nothing is harmless but dead; check with the command below.

## Adding a language

1. Copy `zh_CN.json` to `lang/<code>.json` and change `$meta`.
2. Translate the values. The file is next to the executable (`bin/lang/` in a build tree,
   `resources/lang` in a package), so no rebuild is needed: put the file there and pick the
   language in Settings.
3. `nadir_add_lang` copies `lang/` into the build tree, so a rebuild is only needed for a new file
   to appear in the source tree's list.

## Finding the strings

The list comes from the running interface, not from a regular expression over the sources:

```sh
NADIR_Station --dump-ui-strings /tmp/ui.json
```

That builds every page, walks the widgets and writes a skeleton with the exact keys. Merge the new
keys into the language file; the command also shows which entries of a language file no longer
match anything.

## What is not covered by the widget walk

Text created at run time — status lines, log entries, message boxes composed with `.arg()` — never
sits in a widget long enough for the walk to see it. Those strings go through `nadir::tr_()`:

```cpp
statusBar()->showMessage(nadir::tr_("Enter a valid IPv4 or IPv6 address."), 8000);
```

`tr_()` takes UTF-8 and returns the translation for the current language, or the source text when
there is none. The same JSON covers both: a key is a key whether it came from a widget or a call.

## Layout and widgets

Static text is translated after the window is built (`I18n::translate`) and again on every language
change (`I18n::retranslate`). Each widget remembers its English source and the text that was
applied, so switching `en → zh_CN → en` round-trips exactly and a label the application updates
later (an SNR readout, for instance) is not overwritten with a stale translation.

Dialogs are created after that pass, so translate them where they are shown:

```cpp
QMessageBox box(this);
box.setText(nadir::tr_("Delete the observation?"));
nadir::I18n::instance().translateDialog(&box);
box.exec();
```
