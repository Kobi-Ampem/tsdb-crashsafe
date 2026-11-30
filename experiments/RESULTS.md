# Experiment results

Every run with its settings and results, failures included, newest last.

## 2026-11-24: first crash trials (WAL only), and planted bugs

- **Command.** `make build/crashtest && build/crashtest --trials 2000 --seed 100000`, then the
  same with `--plant skip-sync`, `--plant skip-dir-sync` and `--plant skip-truncate`.
- **Engine state.** WAL plus in-memory table only (no segments yet). Workloads: 200 to 2,000
  steps, 4 series, 4% syncs, 0.5% clean close-and-reopen, 3% late or overwriting points, a
  quarter of trials in sync-every-write mode. One power cut per trial at a random I/O operation.

| build | trials failed | acknowledged points checked | trials with a torn WAL tail | time |
|---|---|---|---|---|
| engine as written | **0 / 2000** | 976,782 | 892 | 12.2 s |
| planted: file syncs do nothing | 1878 / 2000 | (stops at first failure) | 1823 | 4.5 s |
| planted: directory syncs do nothing | 965 / 2000 | | 445 | 6.4 s |
| planted: torn tail not truncated | 892 / 2000 | | 892 | 13.0 s |

Failure reasons with planted bugs: skip-sync, 1,411 "acknowledged point missing" and 467 "older
than the acknowledged value"; skip-dir-sync, 965 "acknowledged point missing"; skip-truncate,
892 "write after recovery lost on reopen".

**Reading.**
- The engine kept every acknowledged write through 2,000 random power cuts.
- Each planted bug is caught. Skip-truncate fails exactly in the 892 trials that had a torn tail
  to leave, which is the only time that bug can matter. The 122 skip-sync trials that passed had
  nothing acknowledged before the cut, or the random tear happened to keep every unsynced byte.
- Skip-dir-sync fails about half the time because the WAL file's creation is then never made
  durable: it is the one pending directory change, and faultfs keeps a random prefix of pending
  changes (none or this one), so in about half the trials the whole log file is gone.
- About 6 ms per trial, so 10,000 trials take about a minute.
