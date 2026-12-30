# Engineering log

Real bugs (symptom, root cause, fix, lesson) and failed ideas (with numbers), newest last.

## 24 Nov 2026: faultfs passed a null pointer to memcpy

- **Symptom.** The first crash-trial run under UndefinedBehaviorSanitizer stopped at once:
  `src/faultfs.c:199: runtime error: null pointer passed as argument 2, which is declared to
  never be null`.
- **Root cause.** Syncing a file that had never been written copied its content with
  `memcpy(copy, n->data, 0)` while `n->data` was still NULL. With a length of 0 nothing is
  copied, but passing NULL is undefined behaviour in C all the same, and the faultfs unit tests
  never synced an empty file. The same pattern was in the code that builds a file's surviving
  content.
- **Fix.** Skip the copy when the length is 0, in both places, and a test that syncs an empty
  file.
- **Lesson.** Run test infrastructure under the sanitizers too; a bug in the simulator would
  quietly weaken every crash test built on it.

## 24 Nov 2026: the crash harness had a blind spot (found by planting a bug)

- **Symptom.** To prove the crash trials can fail, the harness can plant known durability bugs
  by wrapping faultfs. Skipping file syncs was caught in 284 of 300 trials and skipping directory
  syncs in 145, but leaving a torn WAL tail in place (not truncating it on recovery) was caught
  in 0 of 300.
- **Root cause.** That bug is real: new records are appended after the damaged tail, and the
  next recovery stops at the damage and loses them. The harness wrote one point after recovery
  and reopened, but never checked that the point was still there.
- **Fix.** After the reopen, the harness queries the point written after recovery. The planted
  bug is now caught in 130 of 300 trials, exactly the trials that had a torn tail to leave.
- **Lesson.** A test suite that never fails proves little; plant the bugs it is meant to catch
  and see whether it does.

## 24 Nov 2026: faultfs passed a null pointer to memcpy again (found by the fuzz driver)

- **Symptom.** The first run of the fuzz driver stopped at once under UndefinedBehaviorSanitizer:
  `src/faultfs.c:180: runtime error: null pointer passed as argument 1`.
- **Root cause.** The same mistake as the earlier faultfs fix, in a third place: appending zero
  bytes to a file that had never been written called `memcpy(NULL + 0, buf, 0)`. The earlier
  fix covered sync and the surviving-content copy but not append. The fuzz driver writes its
  input into faultfs as a file, and one of its first inputs was empty.
- **Fix.** Append returns early for zero bytes; the empty-file test now appends zero bytes too.
- **Lesson.** When a bug class turns up, search for every instance of the pattern (here, every
  memcpy whose source or destination can be an unallocated buffer), not just the one reported.
  A search after this fix found no others in faultfs.

## 24 Nov 2026: out-of-bounds read on a series record with id 0 (found by fuzzing)

- **Symptom.** The WAL fuzz target, once checksums were skipped in fuzz builds, stopped within
  5,000 inputs: AddressSanitizer reported a heap-use-after-free read in `replay_record`
  (`src/db.c:55`) during `tsdb_open`.
- **Root cause.** The "use after free" was really an out-of-bounds read that happened to land
  on freed memory. A series record carrying id 0 passed the test `id <= db->nseries`, and the
  code compared names with `db->series[id - 1]`, which is `db->series[-1]`. The first version
  of replay rejected id 0, because it required `id == nseries + 1`; the bug came in with the
  flush commit, when a branch was added for series already known from a segment's name table.
- **Reachability.** Only a record whose checksum is valid but whose contents are wrong: our
  writer never produces id 0, and random corruption passes CRC-32C about once in four billion
  times. Still a memory-safety bug in the code that reads untrusted disk contents.
- **Fix.** Reject id 0 first. New test `test_wal_bad_records` builds WALs with checksummed but
  impossible records (id 0, skipped ids, empty names, a known id with a new name, points for
  unknown series, wrong lengths, unknown types) and checks each makes recovery fail cleanly.
- **Lesson.** Checksums protect against corruption, not against our own parsing mistakes; to
  fuzz the code behind them, fuzz builds must skip them. With checksums on, only 42 of 20,000
  mutated segments even reached the parser.

## 24 Nov 2026: newer clang rejects the segment magic strings

- **Symptom.** Compiling with clang 22 (through the `ziglang` package, since this laptop has
  only gcc): `initializer-string for character array is too long, array size is 8 but
  initializer has size 9` in `src/segment.c`, an error under `-Werror`. gcc 13 says nothing.
- **Root cause.** `static const char HEAD_MAGIC[8] = "TSDBSEG1"` drops the string's terminating
  NUL. Legal C and intended (only 8 bytes go to disk), but clang 21 and later warn about it.
- **Fix.** Let the arrays include the NUL (`[]`); the code already copies and compares exactly
  8 bytes. Checked warning-free with clang 22.
- **Lesson.** Build with a second, newer compiler before CI does; warnings differ by version.

## 24 Nov 2026: recovery missed its target, 3 s to open a 64 MB WAL

- **Symptom.** The first benchmark run opened a 64 MB WAL (2.2 million points) in 2,988 ms,
  against the one-pager's target of under 1 s. 16 MB took 743 ms.
- **Root cause.** A counting I/O layer showed 4,413,794 reads for 2,206,896 records: replay read
  each record's header and then its body with separate `pread` calls. The time went on system
  calls, not on checking or decoding.
- **Fix.** Replay reads 1 MB chunks into a buffer big enough for a chunk plus the longest
  record, and parses records out of it, refilling when a record runs past the end. Same file
  opened in 135 ms with 31 reads. New test `test_wal_chunks`: about 5 MB of records up to
  200 KB, many straddling chunk boundaries, read back byte for byte, and a torn tail cut 5 MB
  into the file.
- **Lesson.** Count system calls before optimising anything else; a 27-fold gain came from
  changing nothing about the data, only how it is read.

## 24 Nov 2026: queries spent 82% of their time sorting (found against the SQLite baseline)

- **Symptom.** In the first benchmarks a full scan of one series (200,000 points) took 25 ms
  in tsdb against 15 ms in SQLite, although tsdb reads 26 times fewer bytes.
- **Root cause.** No profiler was available (`perf_event_paranoid` is 4 on this laptop), so the
  query was split with timers: decoding all blocks took 3.5 ms of 20.5 ms; the other 16.9 ms
  went to copying every point into one buffer and sorting it with `qsort` to merge segments and
  memory, although each source is already sorted.
- **Fix.** A k-way merge of the sorted sources (at most max_segments + 1 of them), keeping the
  newest source's value on equal timestamps. Same query: 3.0 ms. 2,000 crash trials, which
  check last-write-wins with unique values, still pass.
- **Lesson.** A baseline is useful mostly for the surprises it shows. Without the SQLite
  numbers, 25 ms would have looked fine.

## 24 Nov 2026: tsdbd kept running a stopped database (found re-reading decision 0002)

- **Symptom.** Decision 0002 said `tsdbd` exits after an I/O error so a supervisor restarts it.
  Reading the server loop against it: after a failed sync the daemon replied `ERR` and kept
  serving, while the database refused every write with `TSDB_EFAILED`. A sensor node would see
  errors forever and nothing would run recovery.
- **Fix.** `server_handle` returns 1 when a command hit `TSDB_EIO` or `TSDB_EFAILED`; the
  server loop then closes its clients and returns an error, and `tsdbd` exits with status 1.
  Test: a database on faultfs loses power during `SYNC`; the handler reports the stop for that
  command and for the next write, while `PING` still answers.
- **Lesson.** Check decision records against the code they describe; prose drifts from code in
  both directions.

## 30 Dec 2026: a block range that wraps round 64 bits passed the bounds check (found by libFuzzer in CI)

- **Symptom.** The `fuzz` job failed on GitHub in five of the six runs from 2 to 4 December:
  `libFuzzer: out-of-memory (malloc(4294967295))` in `segment_read_block`, called from the
  segment fuzz target. The `test` jobs passed.
- **Root cause.** `segment_open` checked each block with `b->off + b->len > names_off`. The
  offset is 64 bits and comes from the file, so the sum can wrap: offset `0xFFFFFFFF00000021`
  plus length `0xFFFFFFFF` is 32, which looks fine. The block was accepted and reading it asked
  for 4 GB. Offset and length are neighbours in the index entry, so eight `0xFF` bytes written
  across both are enough to produce it.
- **Reachability.** Only an index whose checksum is valid but whose contents are wrong, as with
  the id 0 bug: normal builds verify the checksum first. The read itself then failed, so the
  harm was the huge allocation, not wrong data.
- **Fix.** Compare without adding: `off > names_off || len > names_off - off`. `test_segment`
  now writes five impossible ranges with a recomputed checksum; before the fix the two that wrap
  were accepted. The WAL reader's similar sum is safe: its length is capped first and its offset
  never passes the file size.
- **Check.** libFuzzer (clang 18, on this laptop) on the old code: the same crash after 541,768
  inputs. On the fixed code: 12,596,535 inputs in 240 s, no crash, and the old crashing input is
  handled.
- **Lesson.** Never add untrusted numbers inside a bounds check; subtract from the known limit.
  The local mutation driver did not find this in 1,000,000 inputs, so the libFuzzer job is not
  optional, and it was red for weeks before the failure was dealt with: look at CI after every push.
