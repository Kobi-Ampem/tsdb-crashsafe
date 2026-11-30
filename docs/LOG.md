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
