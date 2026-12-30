# rawa — First-Pass Optimization & Security Audit

Summary of performance optimizations, memory-safety hardening, and security fixes applied to `rawa` (originally developed as `zdrive`), verified against a **10,000-note** synthetic corpus, a **10,000-line** single note, malformed/hostile inputs, and **ASan + UBSan + LeakSanitizer**.

---

## Executive Benchmark Summary (Before vs. After)

Test corpus: **10,000 `.md` notes** (~8 MB total across 50 category folders) and a **10,000-line** Markdown note, compiled with `-std=c11 -O2`.

| Metric | Before | After | Delta |
|---|---:|---:|---|
| 10,000 notes cold/warm startup | 123.1 ms | **87.5 ms** | **1.4× faster** |
| 10,000 notes reload (`r`) | 93.35 ms | **83.21 ms** | Faster + invalidates cache |
| 10,000 notes RSS memory | 8.3 MiB | **8.3 MiB** | ~850 B/note |
| Live `/` search — 1st char (`9`) | 6.24 ms | **1.14 ms** | **5.5× faster** |
| Live `/` search — 2nd char (`99`) | 8.09 ms | **0.67 ms** | **12× faster** |
| Live `/` search — 3rd char (`998`) | 7.07 ms | **0.06 ms** | **118× faster** |
| Live `/` search — 4th char (`9987`) | 7.72 ms | **0.02 ms** | **386× faster** |
| 10,000-line note scroll (`j`, `G`) | 2.40 ms | **0.02 ms** | **120× faster** (0 allocs/frame) |
| Idle CPU wakeups | 10 / sec | **0 / sec** | Blocks in `poll(-1)` |
| 22-note personal corpus startup | — | **0.59 ms** | Instant |

---

## Performance Optimizations

### 1. Cached Wrapped Markdown Rendering (`src/tui.c`)

- **Problem:** Every scroll step (`j`, `k`, `PgDn`, mouse wheel) in Note View called `build_markdown_doc()`, re-parsing the entire Markdown file, word-wrapping every line, and `malloc`/`free`-ing every rendered line string on every frame. On a 10,000-line note, each scroll keystroke took **2.40 ms** and performed ~10,000 heap allocations.
- **Solution:** Cache the pre-wrapped `rdoc_t` document keyed by `(note_idx, term_cols, reload_gen)` and reuse it across scroll frames. Invalidate automatically on note change, terminal resize (`SIGWINCH`), or note reload/edit/delete (`app->reload_gen++`), and free cleanly in `zd_tui_shutdown()`.
- **Before vs. After:**
  ```c
  // Before: rebuilt and freed on every single scroll frame
  rdoc_t doc;
  rdoc_init(&doc);
  build_markdown_doc(note, cols, &doc);
  // ... draw visible slice ...
  rdoc_free(&doc);
  ```
  ```c
  // After: build once per (note_idx, cols, reload_gen), reuse on scroll
  if (!g_note_cache.valid || g_note_cache.note_idx != note_idx ||
      g_note_cache.cols != cols || g_note_cache.reload_gen != app->reload_gen) {
      note_cache_clear();
      rdoc_init(&g_note_cache.doc);
      build_markdown_doc(note, cols, &g_note_cache.doc);
      g_note_cache.valid = true;
      g_note_cache.note_idx = note_idx;
      g_note_cache.cols = cols;
      g_note_cache.reload_gen = app->reload_gen;
  }
  ```
- **What the change did:** Moves Markdown parsing and word-wrapping off the scroll hot path so scrolling only copies the visible slice of pre-formatted lines into the output frame buffer.
- **How tested:** Timed `j` and `G` scroll events on a 10,000-line Markdown note in a PTY, plus ASan/LSan leak checks across note switches, resizes, reloads, and exit.
- **Result:** Scroll time dropped from **2.40 ms → 0.02 ms** (120× faster, 0 heap allocations per scroll frame, 0 leaks).

---

### 2. Fast Incremental Live Search (`src/notes.c`)

- **Problem:** `zd_app_filter()` ran a nested `tolower()` substring scan over `title`, `category`, `first_cmd`, and full `content` across all `N` notes on every keystroke—even when the user simply typed one more character (narrowing the previous match set) and even though `first_cmd` is already a substring of `content`. At 10,000 notes, every single keystroke took **6–8 ms**.
- **Solution:**
  1. Pre-lowercase the search needle once and use a 256-byte lookup table (`g_lower_tbl`) with a fast first-byte match check (`c == c0_lo || c == c0_hi`) before entering the inner comparison loop.
  2. Drop the redundant `first_cmd` scan (already covered by `content`).
  3. Add **incremental narrowing**: track `app->prev_query`; if the new query extends `prev_query`, filter only `app->filtered[]` instead of all `app->notes.items[]`. Reset `prev_query` on reload/delete via `zd_app_filter_reset()`.
- **Before vs. After:**
  ```c
  // Before: rescanned all N notes + redundant first_cmd + tolower() per byte
  for (size_t i = 0; i < app->notes.count; i++) {
      if (contains_icase(n->title, q) || contains_icase(n->category, q) ||
          contains_icase(n->first_cmd, q) || contains_icase(n->content, q)) ...
  }
  ```
  ```c
  // After: 256-byte lowercase table + first-byte fast skip + incremental narrowing
  static bool contains_icase_prepared(const char *hay, const unsigned char *needle_lc,
                                      size_t nlen, unsigned char c0_lo, unsigned char c0_hi) {
      const unsigned char *p = (const unsigned char *)hay;
      while (*p) {
          if (*p == c0_lo || *p == c0_hi) {
              size_t i = 1;
              while (i < nlen && p[i] && g_lower_tbl[p[i]] == needle_lc[i]) i++;
              if (i == nlen) return true;
          }
          p++;
      }
      return false;
  }

  bool narrow = (plen > 0 && qlen > plen &&
                 strncmp(app->query, app->prev_query, plen) == 0);
  if (narrow) {
      for (size_t i = 0; i < app->filtered_count; i++) { /* scan only prior hits */ }
  } else {
      for (size_t i = 0; i < app->notes.count; i++) { /* full scan */ }
  }
  ```
- **What the change did:** Eliminates per-byte `tolower()` function/locale overhead, removes redundant `first_cmd` scanning, and shrinks the search space on every additional typed character.
- **How tested:** Typed `/9987` sequentially against 10,000 notes in a PTY and measured frame-to-frame render completion for each keystroke, plus backspace/clear/reload behavior.
- **Result:** First keystroke dropped from **6.24 ms → 1.14 ms**; subsequent keystrokes dropped from **~7–8 ms → 0.67 ms / 0.06 ms / 0.02 ms**.

---

### 3. Syscall Reduction During Directory Scan (`src/notes.c`)

- **Problem:** `scan_dir()` called `stat(full, &st)` on every directory entry, and `read_file_text()` then called `open()` + `fstat()`. Across 10,000 files, that caused **10,000 unnecessary `stat()` syscalls** (and also `stat()`'d non-Markdown files before checking their extension).
- **Solution:** Use Linux's `dirent->d_type` fast path (`DT_REG` / `DT_DIR`), check `.md`/`.markdown` extension before any syscall, and only fall back to `stat()` for `DT_LNK` or `DT_UNKNOWN` (e.g., filesystems without `d_type`).
- **Before vs. After:**
  ```c
  // Before: stat() every single entry unconditionally
  struct stat st;
  if (stat(full, &st) != 0) continue;
  if (S_ISDIR(st.st_mode)) ...
  else if (S_ISREG(st.st_mode) && has_md_ext(name)) ...
  ```
  ```c
  // After: use d_type fast path, check extension first, stat() only LNK/UNKNOWN
  if (dt == DT_REG) {
      if (!has_md_ext(name)) continue;
      is_reg = true;
  } else if (dt == DT_DIR) {
      is_dir = true;
  } else {
      /* stat() fallback for DT_LNK / DT_UNKNOWN */
  }
  ```
- **What the change did:** Cuts per-file metadata syscalls in half during startup and `r` reloads and skips non-Markdown files without touching the kernel.
- **How tested:** Benchmarked cold/warm startup across 10,000 notes in 50 subdirectories.
- **Result:** Startup time dropped from **123.1 ms → 87.5 ms**.

---

### 4. Linear-Time Inline Markdown Parsing (`src/tui.c`)

- **Problem:** In `append_inline_md()`, encountering an unmatched `` ` `` or `**` scanned to the end of the line on every occurrence—worst-case `O(L²)` on lines with thousands of unmatched delimiters.
- **Solution:** Track `no_more_bt` and `no_more_bold` booleans. Once a forward search reaches the end of the slice without finding a closing delimiter, skip future searches for that delimiter on the remainder of the line—guaranteeing strict `O(L)` time.
- **Before vs. After:**
  ```c
  // Before: rescanned to end-of-line on every unmatched '`' or '**' (O(L^2))
  if (s[i] == '`') {
      const char *end = memchr(s + i + 1, '`', len - i - 1);
      if (end && end > s + i + 1) { /* emit code span */ }
  }
  if (i + 1u < len && s[i] == '*' && s[i + 1u] == '*') {
      for (size_t j = i + 2u; j + 1u < len; j++) { /* scans to end every time */ }
  }
  ```
  ```c
  // After: stop searching once no closing delimiter exists (strict O(L))
  bool no_more_bt = false, no_more_bold = false;
  if (!no_more_bt && s[i] == '`') {
      const char *end = memchr(s + i + 1, '`', len - i - 1);
      if (!end) no_more_bt = true;
      else if (end > s + i + 1) { /* emit sanitized code span */ }
  }
  if (!no_more_bold && i + 1u < len && s[i] == '*' && s[i + 1u] == '*') {
      const char *end = NULL;
      for (size_t j = i + 2u; j + 1u < len; j++) {
          if (s[j] == '*' && s[j + 1u] == '*') { end = s + j; break; }
      }
      if (!end) no_more_bold = true;
      else if (end > s + i + 2u) { /* emit sanitized bold span */ }
  }
  ```
- **What the change did:** Caps inline Markdown scanning to at most one failed forward scan per delimiter per line, preventing quadratic CPU stalls on pathological lines.
- **How tested:** Opened a 60 KB single-line note filled with 4,000 unmatched `**` and 4,000 unmatched `` ` `` tokens under ASan/UBSan and timed rendering.
- **Result:** Rendered in **0.33 ms** and scrolled in **0.02 ms**.

---

### 5. Zero-Wakeup Idle Event Loop (`src/main.c`)

- **Problem:** The main loop called `zd_tui_poll_event(100)` unconditionally, waking up 10 times per second even when idle with no status toast to expire.
- **Solution:** Pass `poll_ms = (app.status_ticks > 0) ? 100 : -1`, so `poll()` sleeps indefinitely when idle and wakes immediately on input or `SIGWINCH`.
- **Before vs. After:**
  ```c
  // Before
  zd_event_t ev = zd_tui_poll_event(100);
  // After
  int poll_ms = (app.status_ticks > 0) ? 100 : -1;
  zd_event_t ev = zd_tui_poll_event(poll_ms);
  ```
- **What the change did:** Eliminates periodic timer wakeups when `rawa` is sitting open in a terminal tab with no active toast notification.
- **Result:** Idle wakeups dropped from **10/sec → 0/sec**.

---

## Security & Memory Stability Fixes

### 6. Terminal Escape Injection & UTF-8 Sanitization (`src/tui.c`)

- **Problem:** Two gaps existed when rendering untrusted `.md` files:
  1. `append_inline_md()` emitted bytes inside `` `...` `` and `**...**` via raw `fb_append()`, bypassing `< 0x20` filtering—so raw `\x1b]52;...` (OSC 52 clipboard hijack) inside backticks or bold could reach the terminal emulator.
  2. Neither `fb_append_trunc()` nor `append_inline_md()` filtered `0x7F` (`DEL`), invalid UTF-8 sequences, or UTF-8-encoded **C1 control characters** (`U+0080`–`U+009F`, i.e. `0xC2 0x80`–`0x9F`, which include 8-bit CSI `\u009b` and OSC `\u009d`).
- **Solution:** Implemented `utf8_inspect()` + `fb_append_sanitized()` and routed **all** rendered note text (titles, categories, code blocks, inline code, bold, and body text) through it. It validates multi-byte UTF-8 continuation bytes and strips C0 (`< 0x20`), `DEL` (`0x7F`), C1 (`U+0080`–`U+009F`), and invalid bytes.
- **Before vs. After:**
  ```c
  // Before: inline spans bypassed filtering, and C1/DEL/invalid UTF-8 passed through
  fb_append(b, s + i + 1, (size_t)(end - (s + i + 1)));
  // ...and in main loop:
  else if ((unsigned char)s[i] >= 0x20u) fb_append(b, s + i, 1);
  ```
  ```c
  // After: strict UTF-8 validator blocking C0 (<0x20), DEL (0x7F), C1 (U+0080..U+009F), bad bytes
  static size_t utf8_inspect(const char *s, size_t rem, bool *printable) {
      *printable = false;
      unsigned char b0 = (unsigned char)s[0];
      if (b0 < 0x80u) { *printable = (b0 >= 0x20u && b0 != 0x7fu); return 1; }
      if ((b0 & 0xe0u) == 0xc0u) {
          if (rem < 2 || (((unsigned char)s[1] & 0xc0u) != 0x80u) || b0 < 0xc2u) return 1;
          if (b0 == 0xc2u && (unsigned char)s[1] < 0xa0u) return 2; /* drop C1 controls */
          *printable = true; return 2;
      }
      /* ...validates 3-byte & 4-byte continuation bytes similarly... */
  }

  // Routed through fb_append_sanitized() inside inline code/bold and fb_append_trunc():
  fb_append_sanitized(b, s + i + 1, (size_t)(end - (s + i + 1)));
  ```
- **What the change did:** Blocks untrusted `.md` files from injecting terminal escape sequences (such as OSC 52 clipboard hijacks or 8-bit CSI/OSC controls) anywhere in titles, categories, code blocks, inline code, bold text, or paragraphs, and prevents malformed UTF-8 from misaligning columns.
- **How tested:** Crafted a hostile `.md` file containing OSC 52 (`\x1b]52;c;...`) in the title, code block, inline code, and bold span, plus C1 (`\xc2\x9b`, `\xc2\x9d`), `DEL` (`\x7f`), NUL (`\x00`), and invalid UTF-8 (`\xff\xfe\x80`). Asserted none of those control sequences appeared in the PTY output stream.

---

### 7. Symlink Containment, Cycle Detection & Flag-Injection Prevention (`src/notes.c`, `src/main.c`)

- **Problem:**
  1. `zd_note_create()` blocked `..` path segments, but a symlinked category directory inside `note-location` (e.g., `escaped_cat -> /tmp/outside`) could allow `n` (create) or `scan_dir()` to escape `note-location`.
  2. Symlink directory cycles (e.g., `ln -s .. loop_up`) would recurse up to `ZD_MAX_DEPTH` (8), duplicating notes.
  3. Passing a relative `-d` directory with a filename starting with `-` (e.g., `-flagfile.md`) could pass `-flagfile.md` to an editor without a leading `/`, potentially parsed as a CLI flag.
- **Solution:**
  1. Canonicalize `cfg->note_dir` with `realpath()` on load so every `full_path` is absolute (always starts with `/`).
  2. Added `zd_path_within_dir(root, candidate)` using `realpath()` and enforced it on symlinked directories in `scan_dir()`, on new/existing target paths in `zd_note_create()`, and on the parent directory before `unlink()` in `handle_delete_confirm_event()`.
  3. Added an ancestor `(st_dev, st_ino)` stack in `scan_dir()` using `fstat(dirfd(d))` so directory cycles abort immediately at depth 1.
- **Before vs. After:**
  ```c
  // Before: no symlink containment check on scan/create/delete, no cycle tracking, relative note_dir kept as-is
  if (S_ISDIR(st.st_mode)) {
      scan_dir(notes, root_dir, rel, depth + 1);
  }
  // ...in delete:
  if (unlink(path_copy) != 0) { ... }
  ```
  ```c
  // After: realpath() canonicalization + containment guard + (dev, ino) ancestor cycle check
  bool zd_path_within_dir(const char *root_dir, const char *candidate_path) {
      char *r_root = realpath(root_dir, NULL), *r_cand = realpath(candidate_path, NULL);
      if (!r_root || !r_cand) { free(r_root); free(r_cand); return false; }
      size_t rlen = strlen(r_root);
      bool inside = (strcmp(r_cand, r_root) == 0) ||
                    (strncmp(r_cand, r_root, rlen) == 0 &&
                     (r_root[rlen - 1u] == '/' || r_cand[rlen] == '/'));
      free(r_root); free(r_cand);
      return inside;
  }

  // In scan_dir(): abort directory cycles via (st_dev, st_ino) & block escaping dir symlinks
  for (int i = 0; i < anc_count; i++)
      if (ancestors[i].dev == dst.st_dev && ancestors[i].ino == dst.st_ino) { closedir(d); return; }
  if (dt == DT_LNK && !zd_path_within_dir(root_dir, probe)) continue;

  // In zd_note_create() and delete: verify target stays within canonical cfg->note_dir
  if (!zd_path_within_dir(cfg->note_dir, parent_dir)) return false;
  ```
- **What the change did:** Guarantees `rawa` cannot read, create, edit, or delete files outside `note-location` via symlinks, stops symlink cycles on step 1 without duplicating notes, and ensures filenames starting with `-` are always passed to the editor as absolute `/.../-file.md` paths instead of CLI flags.
- **How tested:** Under ASan/UBSan, placed `loop_up -> ..`, `escaped_cat -> ../outside` (containing `secret.md`), and `-flagfile.md` in a test directory. Verified `secret.md` was never loaded, `nescaped_cat/pwn` and `n../outside_pwn` were blocked, and pressing `e` on `-flagfile.md` passed an absolute `/.../-flagfile.md` path to the editor.

---

### 8. Overflow & Tiny-Terminal Guards (`src/tui.c`)

- **Problem:** `fb_append()` doubled `nc *= 2` without checking `SIZE_MAX` overflow, and extreme terminal dimensions (`rows < 5` or `cols < 12`) could produce negative or zero column budgets during layout math.
- **Solution:** Added `SIZE_MAX` overflow guards in `fb_append()` and a clean `"Terminal too small"` guard at the entry of `zd_tui_render()`.
- **Before vs. After:**
  ```c
  // Before: unchecked addition/doubling and no minimum terminal size guard
  if (b->len + n + 1u > b->cap) {
      size_t nc = b->cap ? b->cap : 4096u;
      while (nc < b->len + n + 1u) nc *= 2u;
      ...
  }
  ```
  ```c
  // After: overflow-safe capacity growth + minimum viewport guard
  if (n > SIZE_MAX - b->len - 1u) return;
  size_t need = b->len + n + 1u;
  if (need > b->cap) {
      size_t nc = b->cap ? b->cap : 4096u;
      while (nc < need) nc = (nc > SIZE_MAX / 2u) ? need : (nc * 2u);
      ...
  }

  // At entry of zd_tui_render():
  if (app->term_rows < 5 || app->term_cols < 12) {
      const char *tiny = "\033[2J\033[H\033[2mTerminal too small\033[0m";
      write_all_stdout(tiny, strlen(tiny));
      return;
  }
  ```
- **What the change did:** Prevents integer wraparound during frame-buffer growth and avoids negative-width layout math or garbled output when a Ghostty split/window is shrunk to tiny dimensions.
- **How tested:** Sent live `SIGWINCH` resizes (`3×8` → `5×12` → `24×100`) under ASan + UBSan and verified zero crashes or UB.

---

## Verification Matrix

All tests were executed in an isolated temporary directory (removed afterward) with `/home/sawa/devenv/vibing/zdrive/notes` left untouched:

- **Sanitizers:** `-fsanitize=address,undefined` with `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` and `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1` → **0 leaks, 0 memory errors, 0 UB**.
- **Teardown & Error Recovery:** Verified `SIGTERM` restores alt-screen (`\x1b[?1049l`), cursor (`\x1b[?25h`), and SGR mouse (`\x1b[?1006l\x1b[?1000l`); verified broken `editor = /nonexistent` recovers cleanly to the TUI with a status error; verified `{{title}}` template expansion is single-pass (non-recursive).
- **Compilers:** Clean builds with zero warnings under both `gcc` and `clang` (`-std=c11 -O2 -Wall -Wextra -Wpedantic`).

---

## Additional Architectural Notes

- **Why `Esc` shows ~25 ms in benchmarks:** `zd_tui_poll_event()` waits up to 25 ms after receiving `0x1b` to distinguish a bare `Esc` press from multi-byte arrow/mouse escape sequences (`\x1b[A`, `\x1b[<...`). This is standard across terminal apps (`vim`, `tmux`) and only applies to bare `Esc`.
- **Scaling ceiling beyond 10,000 notes:** Because `rawa` keeps note bodies in RAM to make full-text `/` search instantaneous (~1 ms at 10,000 notes), memory grows linearly with total Markdown size (~1:1 with file bytes on disk). For typical 1–5 KB command/config notes, 10,000 notes uses ~10–50 MiB RAM and starts in ~90 ms. If you ever scaled to gigabytes of prose, switching to lazy body loading (headers-only startup + on-demand body read) would be the next step.
