# Translations

This folder holds the mod's text, one file per language. The mod reads every
`.json` file here when the game starts and shows the language selected in the
game's own settings.

## Add or change a language

1. Copy `eng.json` and rename the copy to the game language code, for example
   `ukr.json` for Ukrainian. If a file for your language already exists, edit
   it instead and add the lines it lacks from `eng.json`.
2. Replace each value on the right with your translation. Keep the key on the
   left unchanged. Some keys are English captions. Keys such as
   `menu.route.story` and `hud.route.story` have separate English fallbacks
   and let the same term be translated differently in each context.
3. Save the file as UTF-8 and restart the game.

```json
{
  "Back": "Назад",
  "menu.route.story": "Сюжет",
  "Reloading {seconds} s": "Перезарядка {seconds} с"
}
```

Language codes: `eng` English, `rus` Russian, `ukr` Ukrainian, `ger` German,
`fre` French, `ita` Italian, `spa` Spanish, `por` Portuguese, `pol` Polish,
`cze` Czech, `dut` Dutch, `dan` Danish, `nor` Norwegian, `swe` Swedish,
`finn` Finnish, `tur` Turkish, `gre` Greek, `lat` Latvian, `jap` Japanese,
`kor` Korean, `chi1` Traditional Chinese, `chi2` Simplified Chinese,
`viet` Vietnamese, `hin` Hindi, `arab` Arabic, `heb` Hebrew, `thai` Thai.

## Rules

- Words in braces such as `{seconds}` or `{player}` are filled in by the game.
  Keep every one of them, spelled exactly as in the key. A line with a missing
  or renamed placeholder is skipped.
- You may leave lines out. Missing lines appear in English.
- Each key may appear only once per file. Use up to 256 UTF-8 bytes per
  translation. Empty, whitespace-only and overlong translations fall back to
  English.
- A file with a JSON error is skipped entirely and the mod uses English. Check
  commas and quotes, or open the file in an editor that validates JSON. Keep
  this README in the folder so the mod can find other languages even if
  `eng.json` is missing.
- Loader messages start with `Localization:` and go to the Windows debug output,
  which a debug viewer such as DebugView can display.

Reinstalling or updating the mod replaces this folder, so keep a copy of your
own translation files.