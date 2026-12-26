# LightDataDiff - Agent Guide

LightDataDiff is a tiny native Windows program (C++17, Win32) that compares two CSV files by key
columns and shows added, removed and changed rows, cell by cell. It compares CSV files and XLSX
workbooks, in a window or without it (`--json`). One portable `.exe`: no installer, network, telemetry, services or administrator rights.

Priorities, in order: correct result, light, fast, simple. When in doubt, report one change too
many; never hide one.

`SPEC.md` has the rules of the comparison, the limits and the phases. The original brief is not in the
repository: where `SPEC.md` mentions it, `SPEC.md` wins.

## Commands

| Command | Purpose |
|---|---|
| `scripts\build.bat` | Build, run every test, check size and imported DLLs (`TEST_OK`, `BUILD_OK`) |
| `scripts\build.bat app` | Only `build\LightDataDiff.exe` |
| `scripts\build.bat asan` | The tests with AddressSanitizer (`ASAN_OK`). Run it after touching a reader |
| `scripts\build.bat bench` | Also `build\test\bench.exe` |
| `scripts\build.bat window` | Also `build\test\window.exe`: the program with options to measure it and to take pictures (see `measure.cpp`) |
| `python scripts\icon.py` | Draw `resources\app.ico` again |
| `pwsh scripts\package.ps1` | After `build.bat`: the ZIP and its SHA-256 in `build\package`, tested (`PACKAGE_OK`) |
| `build\test\bench.exe make <folder>` | Write pairs of files with known differences |
| `build\test\bench.exe run <old> <new> <key> [cold]` | Median of 7 comparisons, by stage, and memory |
| `build\test\tests.exe fuzz <seconds> [seed]` | Random and damaged files, against the naive code |
| `build\test\tests.exe seed <n>` | Repeat one random case |
| `build\test\tests.exe cases` | Only the fixed cases |

The program does not wait in a console: use `Start-Process -Wait -PassThru` to get its exit code.

## Architecture

- `src\core\` - no Windows calls, no exceptions, no RTTI. Tested without a window.
  - `buffer.*` - `Array`: reserves addresses and commits memory as it grows. Every step can fail.
  - `text.*` - encodings, and numbers compared as decimal text.
  - `value.*` - numbers, dates and booleans of a workbook, and how two cells are compared.
  - `table.*` - a file in memory: UTF-8 text plus the start of each row. Cells point to it.
  - `csv.*` - reads and finds the rows at the same time, 64 bytes at a time.
  - `zip.*`, `xml.*`, `xlsx.*` - own readers, in pieces of 256 KB. A sheet ends in the same `Table`.
  - `compare.*` - columns, keys, states of each row, duplicates, proposed key.
  - `json.*` - result of the automatic mode. `xlsx_write.*` - the workbook that the window exports.
- `src\platform\` - memory, files, threads, arguments, languages (`tr("español", "english")` where the text
  is used) and the automatic mode (`automatic.cpp`).
- `src\ui\` - the window.
  - `window.*` - state, menus, keyboard and actions. `paint.cpp` - everything around the table. `label()` has
    the text of each action: the drawing, the screen reader and the announcements use the same one.
  - The comparison, the search and the export run in threads. The window only gets messages with a number, and
    ignores the ones of an older comparison. After a menu, a dialog or a message box anything can have
    changed: check `numbers_` before going on.
  - The table and the search point to the document: `hold()` and `stop_search()` before it goes to another
    thread. A new screen has other buttons: clear `focus_`, or Enter does something of the one before.
  - `access.*` - UI Automation, loaded when a screen reader asks. Objects are made for what is asked, never
    one per row.
  - `canvas.*` - text with DirectWrite over GDI. Text is drawn cell by cell: a whole row at once is slower.
    Other alphabets need a layout: the font of each letter is asked once, and the letters of the last
    1,024 texts are kept in their places. Never keep the layout itself: it takes up to 18 KB.
  - `document.*` - the comparison ready to be shown: rows of both files, columns and filters.
  - `table.*` - the table: draws only what is visible, and when it moves only what appears.
  - `search.*`, `export.*`, `summary.*` (warnings and notices), `settings.*` (`config.ini`: never paths or
    data), `theme.*`.
- `src\tests\` - `tests.cpp` (cases, failing memory, fuzzing), `naive.*` (slow comparison written
  from `SPEC.md`), `workbook.*` (writes and packs workbooks). Never let these two share code with
  `core`. `bench.cpp`.
- `src\app_version.h` - the only place with the version.
- `.github\workflows\` - `ci.yml` only calls the scripts, so everything can be repeated here. `release.yml` runs with a tag
  `v*` equal to the version: it checks all again and leaves a draft that a person publishes.

## Rules

- Whatever grows with the file goes in an `Array`, and every `init`, `resize`, `push` and `append`
  is checked. Never `std::vector` or `std::string` in the program: without memory they close it.
- Not allowed: iostream, locale, regex, filesystem, thread, unordered_map, wstring, or any
  third-party library. The tests may use anything.
- `string_view::substr` and `at` close the program if the position is after the end: check `npos`
  first.
- Text always has `kPad` zero bytes after its end. Code that reads in blocks depends on it.
- In a sheet the cells are separated by `0xFF`, and `0xF9` to `0xFB` before a cell say its kind.
  UTF-8 never has bytes from `0xF8`, and `append_xml` replaces them: nothing else may add text to
  the table of a workbook.
- Compare a character of several bytes whole, never byte by byte: `†` shares bytes with U+202F. Write
  the rule in `naive.cpp` in another way, or it repeats the mistake and the fuzzing cannot see it.
- What `PartReader::more` gives moves in memory. Never keep a pointer to it across `next`, `need` or
  `find`.
- The scanner in `csv.cpp` and `split_row` must agree on where cells start and end: buffers are
  sized with the count of the first one.
- A new rule of comparison goes in `SPEC.md`, in `core` and in `naive.cpp`, with a case in
  `tests.cpp`.
- Input files are opened read-only and never written, not even with the text of an error: check
  the output path before anything can fail. Output goes to a new temporary file first.
- Files can have 16,384 columns: no loop over columns inside another, nor one pass over the file
  for each column.
- The limit of 400 KB, the list of DLLs and the times of `SPEC.md` are not raised without asking.
- The text of the table uses `DWRITE_RENDERING_MODE_NATURAL`. The one that Windows chooses from 20 pixels
  is four times slower, and with a scale of 150 % it does not reach 60 frames per second.
- The image of the workflows decides the compiler, and so the size: before changing it, build and test with the new one.
  Actions are pinned by commit.
- What `README.md` says must be true in the code. If an option, a limit or a shortcut changes, change it there too.
- Never commit, push, tag or publish unless the user asks.

## Agent-driven Windows UI QA (elevated end-to-end, always)

Follow the global canonical method (`Agent-driven Windows UI QA` in the
user-level AGENTS.md) in every test situation: criteria before the run,
negative controls, condition waits, validated `PrintWindow` captures,
deterministic final-state asserts (output images/files/hashes, logs) to a
numbered log, cleanup asserted. If a surface ever runs elevated, drive and
capture it only from a same-integrity elevated helper (medium-integrity
clicks on elevated windows are dropped by UIPI) and declare UAC approvals;
record blocked steps as `BLOCKED`, never `PASS`.
