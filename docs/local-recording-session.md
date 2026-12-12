# Local recording session

The recorder resolves the optional process export declared below. Existing v1 hosts without the export leave recording disarmed.

```c
uint64_t xiaohu_local_recording_epoch_v1(void);
```

The host returns zero while its mod API is disabled, the title or mode is unknown, a session transition is in progress, or play is multiplayer. Only an authoritative local single-player session may produce a nonzero value. Allocate a fresh value at every local session entry, including reloads of the same title. The query must be thread-safe, nonblocking, and return one coherent snapshot.

The layer's fixed offline XNetworking hint does not identify the title's play mode. The v1 table has no session field. A host without a verified source should return zero.

The recorder polls at tick, manual toggle and rolling-save entry, checks again after snapshot acquisition and before handing a rolling clip to the sink for commit, and discards buffered snapshots and pending manual clips on epoch change. This polling cannot serialize a later mode transition with the sink's filesystem write. An atomic guarantee through publication would require a host-side lease. Audio capture binds its ring to the current epoch when armed and checks that epoch before and after PCM acquisition and snapshot copying.
