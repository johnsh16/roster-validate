# Performance

This page records where roster-validate spends its time, what was changed to
make it faster, and how to measure it. Every change keeps the output byte for
byte the same: the same cleaned CSV, the same error CSV and the same summary
message.

## Measuring

```
make bench                                   # 200,000 rows, 5 encodings
python3 tools/bench.py build/roster-validate 500000 5   # rows, repeats
```

`tools/bench.py` generates a deterministic roster for
[examples/roster-config.json](../examples/roster-config.json) (33 columns,
about 5% of rows with a bad field, about 2% exact duplicates, quoted fields
with embedded delimiters and quotes), writes it as UTF-8 (comma and pipe),
Windows-1252, UTF-16LE and EBCDIC CCSID 37, and reports the best wall time of
the runs and the throughput in MB of input per second.

For a profile, build with `-g` and run Valgrind's callgrind on a smaller file:

```
RV_BENCH_KEEP=/tmp/rv python3 tools/bench.py build/roster-validate 12000 1
valgrind --tool=callgrind ./build/roster-validate -c examples/roster-config.json \
    -e /tmp/rv/e.csv -o /tmp/rv/o.csv /tmp/rv/utf8-comma.csv
callgrind_annotate --inclusive=yes callgrind.out.*
```

## Where the time went (before)

200,000 rows, 50 MB of UTF-8, gcc -O2, one core: **1.77 s, 28 MB/s**. The run
is CPU-bound (1.65 s user, 0.05 s system), so I/O is not the bottleneck.

Callgrind, share of instructions (inclusive):

| Area | Share | Why |
|---|---|---|
| Regex matching (`rv_re_search`, `run`) | 46% | Every search `calloc`s a memo bitmap and a lookahead cache, and every start position `malloc`s a backtracking stack, then frees them. Patterns such as `^$\|^\d{2}$` are not recognised as anchored, so the search restarts at every position of the field. Character classes are a linear scan of ranges after decoding UTF-8. |
| CSV reading (`rv_csv_next`) | 20% | One function call (`nextc`) and one `rv_buf_putc` (with a capacity check through `rv_buf_reserve`) per input byte. |
| Transforms (`rv_xf_apply`) | 14% | Two heap buffers are allocated and freed per call, plus another one or two inside `phone` and `zip`. |
| Writing (`put_quoted`, `rv_out_write`) | ~10% | Each field is written in two to four separate `rv_out_write` calls, each a loop with a `memcpy`. |
| `malloc`/`free` overall | ~20% | Spread over the above. |
| Duplicate hashing | 5% | Byte-at-a-time hashing; acceptable. |
| Encoding detection and decoding | < 3% for UTF-8; ~15% for Windows-1252 and EBCDIC | UTF-8 is copied through; one-byte encodings went through the full refill checks for every byte. |

## Plan

Ordered by expected gain. Each step keeps the behaviour, the public
declarations in `src/rv.h` where possible, and the IBM i rules (C89, no
`inline`, data modules free of locale-dependent C library calls).

1. **Regex: reuse working memory.** Give each compiled regex a workspace
   (memo bitmap, backtracking stack, lookahead cache) that grows as needed
   and is cleared, not reallocated, for each search.
2. **Regex: recognise more anchored patterns.** Compute anchoring from the
   parsed tree, so that `^$|^[A-Z]{2}$` runs once, at position 0, instead of
   once per character.
3. **Regex: ASCII bitmap for character classes**, so ASCII characters (nearly
   all roster data) are tested with one bit lookup.
4. **Regex: avoid the memo when it is not needed.**
5. **CSV: copy runs of ordinary bytes** with one `memcpy` instead of one call
   per byte.
6. **Transforms: reuse buffers** instead of allocating per call.
7. **Output: one write per row**, quoting with `memchr`.
8. **Decoding: a tight loop for one-byte encodings** (Windows-1252, EBCDIC).
9. **Small helpers**: an inline capacity check for `rv_buf_putc`, a word-at-a-time
   ASCII skip in the UTF-8 pre-scan.

## What was done

All in the data modules; `rv.h` gains only private fields and one macro.

| Step | Where | Change |
|---|---|---|
| 1 | `regex.c` | `rv_re` owns a `workspace`; `rv_re_search` no longer allocates. Buffers are freed and the pointers cleared before a new allocation, so an out-of-memory `longjmp` leaves nothing dangling. Lookahead bodies, which run nested, keep their own memory. |
| 2 | `regex.c` | `starts_with_bol()` on the parse tree: `^` at the start of every alternative (no `m` flag) marks the pattern anchored. The example config has 12 such patterns (`^$\|^...`). |
| 3 | `regex.c` | `cclass.ascii[16]` filled after parsing; `I_CLASS` and `I_ANY` skip UTF-8 decoding for ASCII bytes. |
| 4 | `regex.c` | A search first runs **without** the memo bitmap, under a small step budget (64 + 4 × program size + 16 × field length). If that run ends within the budget, its answer is the memoised search's answer: both visit states in the same depth-first order, and the memo only cuts off a state that already failed (it fails again) or that an empty iteration led back to (the run without memo repeats that path until the budget runs out). Otherwise the search is repeated exactly as before: memo, cleared lookahead cache, full 20,000,000-step limit. The comment above `rv_re_search` gives the argument in full. |
| 5 | `csv.c` | `rv_csv_next` scans a run of bytes with a 256-entry stop table (delimiter, quote, CR, LF) and appends it at once; `finish_field` skips the part of a field that has no control characters. |
| 6 | `transform.c` | `rv_xf` owns three work buffers; the last step writes straight to the caller's buffer; `zip` pads in place. |
| 7 | `validate.c` | Rows, error lines and the header are built in one reusable buffer and written with one `rv_out_write`. |
| 8 | `decode.c` | Windows-1252 and EBCDIC decode a run of bytes per pass, on the same loop conditions as before, so the decoded text is cut into the same pieces (this matters: the delimiter is detected on the first piece). |
| 9 | `util.c`, `rv.h`, `decode.c` | `RV_BUF_PUTC` macro; `rv_buf_put`/`rv_buf_putc` call `rv_buf_reserve` only when full; ASCII skipped 8 bytes at a time when checking UTF-8. |

Tried and dropped: memoising only at branch points (SPLIT instructions and
jump targets). It explores the same states, but the validation patterns are
mostly `{n,m}` repeats, which are half SPLITs, so it saved nothing; step 4
removes the memo cost instead.

Considered and not done:

- *Multi-threading.* The program runs as one SQL external procedure call;
  one core is the expected budget on IBM i.
- *Dropping `fsync`.* It is what makes the output safe to load after a crash.
- *A DFA regex engine.* A much larger change; the backtracker is no longer
  dominated by overhead.

## Results

Instructions executed (Valgrind callgrind, deterministic), first 3 MB of each
benchmark file, gcc -O2:

| Input | Before | After | Change |
|---|---:|---:|---:|
| UTF-8, comma | 1,165 M | 596 M | −49% |
| UTF-8, pipe | 1,180 M | 600 M | −49% |
| Windows-1252 | 1,270 M | 669 M | −47% |
| UTF-16LE (with BOM) | 649 M | 372 M | −43% |
| EBCDIC CCSID 37 | 1,254 M | 666 M | −47% |

Wall time, `tools/bench.py` with 200,000 rows (about 50 MB, 100 MB as
UTF-16), best of 5, on a shared 4-core Linux container (timings there vary by
±15% from run to run):

| Input | Before | After |
|---|---:|---:|
| UTF-8, comma | 28–30 MB/s | 43–55 MB/s |
| UTF-8, pipe | 29–31 MB/s | 49–51 MB/s |
| Windows-1252 | 25–30 MB/s | 49–54 MB/s |
| UTF-16LE | 52–57 MB/s | 86–90 MB/s |
| EBCDIC CCSID 37 | 25–27 MB/s | 43–50 MB/s |

About 1.7–1.9× the throughput. What remains is spread out: regex matching
(about 30%, now mostly real work), duplicate hashing (9%), CSV scanning and
field cleanup (17%), and transforms (7%).

## Second round: errors first, and a faster duplicate hash

The error CSV is what the caller waits for; the cleaned file is not on a
deadline. Two further changes:

**Errors-only calls.** `OUTPUT_PATH = '*NONE'` (`-o '*NONE'` on the command
line) validates every row exactly as a full run does and writes the same
error file with the same counts, but formats and writes no cleaned rows and
leaves the input file alone. A later ordinary call writes the cleaned file.
The two-call flow costs more CPU in total (the file is validated twice), but
only the first call is on the caller's critical path. `*NONE` is recognised in
`io.c`, a native module, because on IBM i the path is in the job's EBCDIC
CCSID.

**Duplicate fingerprints with MurmurHash3 x64-128.** The old fingerprint
hashed one byte at a time with two multiplications per byte. Each row's
length-prefixed fields are now gathered into one reused buffer and hashed 16
bytes at a time with MurmurHash3 x64-128, a public-domain hash that passes
the SMHasher quality tests. On little-endian machines it gives the reference
values (checked against the published vector for "The quick brown fox jumps
over the lazy dog"); on IBM i the words are read in big-endian order, which
does not change its quality, and fingerprints are never stored. Duplicate
checking went from about 62 M to 31 M instructions on the 3 MB sample. A new
unit test inserts a million similar distinct rows (no collisions) and checks
that repeats find their first row and that field boundaries count.

Instructions executed, first 3 MB of each benchmark file:

| Input | Previous (full) | Now (full) | Now (errors only) |
|---|---:|---:|---:|
| UTF-8, comma | 595 M | 564 M (−5%) | 510 M (−14%) |
| UTF-8, pipe | 599 M | 568 M (−5%) | 514 M (−14%) |
| Windows-1252 | 668 M | 637 M (−5%) | 584 M (−13%) |
| UTF-16LE | 371 M | 356 M (−4%) | 329 M (−11%) |
| EBCDIC CCSID 37 | 665 M | 634 M (−5%) | 580 M (−13%) |

The instruction counts understate the gain of errors-only on IBM i: they do
not include the disk time for writing and syncing the cleaned file, which for
the 200,000-row benchmark is 59 MB against a 1 MB error file. On this
container the file system absorbs that almost for free; on real disk it is
likely the larger part. `tools/bench.py --errors-only` measures this mode;
`make bench` on the IBM i itself (PASE with gcc) gives the number that
matters.

## The roster as a CLOB

`ROSTER_VALIDATE_CLOB` takes the roster as a CLOB and returns the error CSV
as a CLOB (up to 2 GB each), so the caller no longer writes the CLOB to the
IFS, and reads the error file back from it. The core reads its input through
a source callback (`rv_src`) and writes the error CSV through a sink
(`rv_sink`); the file paths are unchanged and use the same code. The CLOB
input is UTF-8 once fetched (Db2 converts each piece), so it is not analysed for its encoding and
is read exactly once, in 1 MB `SUBSTR` pieces. A file is read twice: once to
detect the encoding and once to validate it. The error CSV is added to the
result 4 MB at a time.

`--memory` and `--clob` on the command line take the same path from memory.
They give the same output as file mode on every benchmark and edge-case file
(72 runs), and the CLOB entry point, run against an in-memory LOB mock, gives
the same results as `--clob` (134 runs, with and without `*NONE`).

## Checking that nothing changed

Every change is meant to leave the output byte for byte the same. Besides
`make test`, `make test-asan` and the fuzzer:

- `tools/compare_builds.py OLD NEW` runs two builds on fuzzed inputs and
  configs and on the benchmark rosters in every encoding, and compares exit
  codes, messages, cleaned files and error files. Against the previous build:
  3,005 cases, no differences. Files cut at sizes around the 64 KB buffer
  boundaries (52 cases, four encodings) were also identical.
- Regex matches, including match positions and "gave up" results, were
  compared between the old and new engine on 300,000 random patterns and
  subjects (with invalid UTF-8 and subjects up to 3,000 bytes) and on
  pathological patterns that need the memoised search or hit the step limit:
  identical.
- Errors-only runs wrote the same error file and returned the same code and
  counts as full runs on all five benchmark rosters (200,000 rows each), and
  `tests/test_cli.py` checks this, that no cleaned or temporary file is left,
  and that the input is untouched. The fuzzer now makes one run in five
  errors-only, under the sanitizers.
- `tests/unit.c` has new checks that a regex and a transform give the same
  answers when reused across fields of different lengths, for anchored
  alternations, lookaheads, and patterns that fall back to the memoised
  search.
