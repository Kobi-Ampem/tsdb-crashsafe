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
