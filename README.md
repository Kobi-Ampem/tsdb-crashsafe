# tsdb-crashsafe

An embeddable time-series storage engine in C that keeps every acknowledged write through a
power cut.

Edge gateways in Ghana log sensor data through dumsor (frequent power cuts). A cut in the middle
of a write can corrupt a file or silently lose readings. This engine uses a write-ahead log,
immutable compressed segments and careful sync ordering, and it is tested by simulating power
cuts thousands of times.

Status: in progress.

## Build and test

```bash
make test    # sanitizer build, all tests
make         # optimised build/libtsdb.a
```
