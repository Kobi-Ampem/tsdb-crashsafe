# Interface for greenhouse-edge-node

The contract between this engine and greenhouse-edge-node, a greenhouse and irrigation-tank
sensor node that stores its readings here. Agreed before either side was built; changes need both sides updated.

## Record format

| field | type | notes |
|---|---|---|
| series | text, 1 to 255 bytes | `<device>.<metric>`, for example `node01.temp_c` |
| timestamp | signed 64-bit integer | milliseconds since 1970-01-01 UTC |
| value | 64-bit float | stored bit for bit |

Series names used by greenhouse-edge-node:

| series | unit |
|---|---|
| `<device>.temp_c` | degrees Celsius |
| `<device>.humidity_pct` | percent |
| `<device>.tank_level_mm` | millimetres of water |
| `<device>.light_raw` | raw ADC reading, 0 to 1023 |
| `<device>.state` | 0 normal, 1 warning, 2 critical |

The same series and timestamp written twice keeps the last value.

## Durability

A reading is **acknowledged** once a sync has completed after it was written. Acknowledged
readings survive a power cut; readings written but not yet synced may be lost (never corrupted).

Choose how readings become durable:
- call `tsdb_sync` (or send `SYNC`) after each batch: the fastest safe option;
- run `tsdbd --sync-ms N`: every accepted `PUT` is durable within N ms;
- `TSDB_SYNC_EVERY_WRITE` / `tsdbd --sync-every-write`: durable before the reply, about 2,100
  writes per second on the development laptop.

## C API (`include/tsdb.h`)

```c
tsdb_t *tsdb_open(const char *dir, const tsdb_options *opt);   /* recovers on open */
int  tsdb_series(tsdb_t *db, const char *name, uint32_t *id);  /* create or look up */
int  tsdb_write(tsdb_t *db, uint32_t id, int64_t ts_ms, double value);
int  tsdb_sync(tsdb_t *db);
int  tsdb_query(tsdb_t *db, uint32_t id, int64_t from_ms, int64_t to_ms,
                tsdb_point_cb cb, void *ctx);                  /* inclusive range */
int  tsdb_compact(tsdb_t *db);
int  tsdb_close(tsdb_t *db);
```

After any I/O error the database refuses further writes (`TSDB_EFAILED`); reopen it to recover.

## Daemon protocol (`tsdbd`)

```
tsdbd <database dir> <socket path> [--sync-ms N] [--sync-every-write]
```

Unix stream socket, one command per line, at most 512 bytes:

| command | reply |
|---|---|
| `PUT <series> <ts_ms> <value>` | `OK`, or `ERR <reason>` |
| `SYNC` | `OK` once everything accepted is durable |
| `QUERY <series> <from_ms> <to_ms>` | one `<ts> <value>` line per point, then `END` |
| `PING` | `PONG` |

Values are printed with 17 significant digits, so they parse back to the same double.

Example session:

```
> PUT node01.temp_c 1700000000000 24.3
< OK
> PUT node01.tank_level_mm 1700000000000 812
< OK
> SYNC
< OK
> QUERY node01.temp_c 1700000000000 1700000060000
< 1700000000000 24.300000000000001
< END
```
