```
sudo apt install libzip-dev libjansson-dev
cc -o clean_zip clean_zip.c -lzip -ljansson
```

```
brew install libzip jansson
cc -o clean_zip clean_zip.c -I/opt/homebrew/include -L/opt/homebrew/lib -lzip -ljansson
```

```
./clean_zip /path/to/bacap_lp.zip
```
merge two or more resource packs:

```
./clean_zip --merge base.zip overlay.zip [more.zip ...]
```

this writes `base.merged.zip`. to choose another output path explicitly:

```
./clean_zip --merge --output merged.zip base.zip overlay.zip [more.zip ...]
```

every input pack is cleaned before it is merged. Packs are applied from left to right, so later packs have higher priority. when files share the same path:

- identical files are stored once.
- JSON objects are merged recursively.
- JSON arrays are appended, with exact duplicate values stored once.
- conflicting JSON scalar values come from the later pack.
- item definitions (`assets/*/items/*.json`) are chained instead: the later pack is checked first, and the earlier pack's model replaces its final fallback. if the later pack's definition has no fallback, it replaces the earlier one and a warning is printed.
- non-JSON files cannot be structurally merged, so a differing file from the
  later pack replaces the earlier one and a warning is printed.

`pack.mcmeta` uses minecraft-specific rules instead of the generic JSON merge: the later description wins, format ranges are combined, and `min_format`/`max_format` are written. minecraft requires the older `supported_formats` (pack) and `formats` (overlay entries) fields when a pack supports format 64 or lower, and rejects them when it doesn't, so they are written or removed to match.

minecraft font files sometimes intentionally use finite JSON number literals outside the range of a C `double` (for example `1e400`). these literals are preserved exactly. if two JSON files containing such values conflict, the later file replaces the earlier file with a warning because Jansson cannot represent the values for a structural merge.

JSON files are parsed and rewritten as strict JSON. before parsing, the cleaner supports `#`, `//`, and `/* ... */` comments as well as trailing commas. comment markers inside strings are preserved. missing commas between values on adjacent lines, missing opening quotes on line-based string values, and accidental line breaks inside strings are repaired conservatively. the same processing is applied to `.mcmeta` files. if a document is still malformed, the cleaner reports its path and location and doesn't create a partial output ZIP.
