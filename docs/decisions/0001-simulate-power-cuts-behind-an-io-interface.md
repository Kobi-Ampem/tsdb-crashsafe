# 0001: simulate power cuts behind an I/O interface

Date: 24 Nov 2026

## Context

The engine's one promise is that an acknowledged write survives a power cut. Testing that needs
a way to cut the power at any point, many thousands of times, on a laptop.

## Options

1. **Kill the process** (`kill -9`) at random moments and reopen.
2. **LazyFS**, a FUSE filesystem from INESC TEC that keeps unsynced data in its own cache and
   can drop it on command.
3. **Virtual machines** with real power-off.
4. **Our own fault-injecting filesystem in memory** (`faultfs`), behind an I/O interface that
   every file operation in the engine goes through.

## Choice

Option 4, with the POSIX implementation as the only other backend.

## Why

- `kill -9` does not simulate a power cut. The process dies but the operating system's page
  cache survives and is written out later, so unsynced data is not lost and the test passes for
  the wrong reason.
- faultfs models exactly what a power cut may do under the usual durability contract: data
  written but not synced may be lost or kept in part (a torn write), and a rename, create or
  delete not followed by a sync of the directory may or may not have happened. It runs in
  memory, so a crash trial takes milliseconds.
- One interface also forces the engine to name every durability step explicitly (sync this
  file, then sync this directory), which is what an interviewer will ask about.
- LazyFS needs FUSE and root setup; VMs are far too slow for thousands of trials on 8 GB.

## Build choices made at the same time

- C11 with a plain Makefile and gcc. This laptop has no clang or CMake, and installing them
  needs administrator rights; nothing here needs them.
- AddressSanitizer and UndefinedBehaviorSanitizer on every test build.
- Fuzz targets use libFuzzer's entry point: CI (whose runners have clang) runs real
  coverage-guided libFuzzer; locally a small driver feeds the same targets random and mutated
  inputs.

## Trade-off accepted

The tests are only as good as the fault model. It does not cover disks or controllers that
acknowledge a flush they never did, bit rot inside synced data (the CRCs detect it, nothing
repairs it), or filesystem behaviour beyond "synced data stays, unsynced data may be lost or
torn, unsynced directory changes may or may not apply". The README lists these.
