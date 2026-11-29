# Production IPC contract

Two shared-memory channels. Both are **fixed size**, both are **mapped once**,
and neither can ever block the stock daemon.

```
  ar_ldy_gnd (STOCK, unmodified)                GlassesUI (STOCK, unmodified)
        |                                                ^
        | LD_PRELOAD                                     | LD_PRELOAD
        v                                                |
  libascent_uart_mirror_tap.so            libascent_frame_overlay.so
        |                                                ^
        | (1) TELEMETRY RING                             | (2) FRAME CHANNEL
        |     /tmp/ascent_ttyS2_tx.ring                  |     /tmp/ascent_map_frame.bin
        |     /tmp/ascent_ttyS2_rx.ring                  |
        v                                                |
                        ascent_map_engine  ---------------
```

---

## 1. Telemetry ring — tap → engine

| | |
|---|---|
| **Transport** | `mmap(MAP_SHARED)` of a fixed-size regular file on tmpfs |
| **Path** | `/tmp/ascent_ttyS2_tx.ring`, `/tmp/ascent_ttyS2_rx.ring` |
| **Direction** | One ring per direction. They are never mixed: a single ring would interleave two independent byte streams and destroy CRSF framing for both. |
| **Size** | 128-byte header + **262 144 bytes** of data = 262 272 bytes, per direction. Never grows, never shrinks. |
| **Framing** | None. It is a raw byte pipe; framing is CRSF's own and is recovered by the consumer's parser. |
| **Permissions** | `0644`, owner-writable. `/tmp` on this device is tmpfs, so the ring costs RAM, not flash. |

**Why 256 KiB:** the observed port is 420000 8N1 = 42 000 B/s, so the ring holds
**5.7 seconds** of worst-case continuous traffic. The engine drains at 20 Hz and
takes at most 32 KiB per tick, i.e. 640 KiB/s, an order of magnitude above the
line rate. Falling 5.7 s behind means the engine is not running.

### Writer (inside the stock daemon) — the rules that matter

1. **Never blocks.** Contention is resolved by a try-lock
   (`__sync_lock_test_and_set`). A failed acquisition **drops the sample** and
   increments `lock_drops`. Dropping mirrored telemetry is always preferable to
   delaying `ar_ldy_gnd` by even one scheduler slice.
2. **Never allocates**, and after attach **makes no syscall** on the mirror
   path. It is a bounds-checked `memcpy` plus two atomics.
3. **Never affects the stock call.** The real `read`/`write` happens first,
   exactly once; its return value is returned verbatim and `errno` is saved and
   restored around all mirror work.
4. **Fails silently and totally.** If the ring cannot be attached — file
   creation refused, `mmap` refused, tmpfs full — the writer is inert. The stock
   daemon behaves exactly as if the library were not loaded.
5. A write larger than the ring keeps only the freshest tail and counts
   `oversize_trims`.

### Reader (the engine)

1. Attaches **read-only** and starts at the current `wpos`, so it never replays
   stale history.
2. **Backpressure policy: none, by design.** The reader exerts no backpressure
   on the writer; that is the point.
3. **Overflow policy: newest-wins.** The writer overwrites the oldest unread
   bytes. The reader detects this (`wpos − rpos > data_bytes`), skips to the
   freshest half of the ring, counts a lap, and signals `restarted` so the CRSF
   parser resynchronises rather than splicing across a discontinuity.
4. Copies through a 4 KiB bounce buffer and then **re-checks** that the writer
   did not lap it mid-copy; a torn chunk is discarded rather than parsed.

### Restart semantics

| Event | Mechanism | Result |
|---|---|---|
| **Writer restarts** (`ar_ldy_gnd` relaunched) | The header carries `epoch`, bumped on every attach. The writer reuses the **same inode** — it never recreates the file — so a reader holding it mapped sees the new epoch. | Reader resets `rpos`, counts a resync, and tells the CRSF parser to drop its partial frame. No splicing. |
| **Reader restarts** (engine relaunched) | Reader attaches fresh at the current `wpos`. | No replay, no gap beyond what was in flight. |
| **Ring file deleted and recreated** | The reader holds the old inode. It detects no new data for 5 s and re-attaches by path. | Recovers within ~5 s. |
| **Writer SIGKILLed while holding the try-lock** | The lock stays set; mirroring stops. The stock daemon is unaffected because it is already dead. The next writer attach resets the header, including the lock. | Fail-safe. The reader sees a frozen `wpos` and reports staleness. |

### Diagnostic capture is a separate thing

| | Live ring | Diagnostic capture |
|---|---|---|
| Enabled | always (if attachable) | only with `ASCENT_TAP_CAPTURE=1` |
| Path | `…_tx.ring` / `…_rx.ring` | `/tmp/ascent_ttyS2_tx.<pid>.bin` |
| Size | fixed 256 KiB, wraps | grows to `ASCENT_TAP_CAPTURE_BYTES`, default 4 MiB, then stops |
| Direction | both, separately | TX only |
| Open mode | `O_RDWR\|O_CREAT`, never `O_TRUNC` | `O_WRONLY\|O_CREAT\|O_APPEND`, pid-suffixed |
| Purpose | production | offline analysis |
| On short write | impossible (memcpy) | counted, abandoned, never retried |

The capture being pid-suffixed and `O_APPEND` is what stops a re-exec'd instance
truncating or interleaving into another instance's file — the pre-fix behaviour.

---

## 2. Frame channel — engine → shim

| | |
|---|---|
| **Transport** | `mmap(MAP_SHARED)`; producer read-write, consumer **read-only** |
| **Path** | `/tmp/ascent_map_frame.bin` |
| **Size** | 120-byte header + 3 × 816 000 = 2 448 120 bytes. Fixed. |
| **Geometry** | 600 × 340 ARGB32, stride 2400 |

### Publication is by rename

The producer builds `/tmp/ascent_map_frame.bin.tmp.<pid>`, sizes it, initialises
the header, and `rename()`s it into place. `rename` is atomic. **The published
path is never opened with `O_TRUNC` and never `ftruncate`d.** A consumer holding
the previous inode keeps a valid, fully-sized mapping — which is exactly what
makes the SIGBUS impossible.

### The seqlock, stated precisely

Publishing frame `F` writes buffer index `F mod 3`, then sets `active = F mod 3`
and `seq = F + 1`, with a full barrier before and after.

A consumer reads `seq0`, reads `active`, copies, reads `seq1`, and **accepts the
copy only if**

```
    seq1 - seq0  <=  A_FRAME_BUFFERS - 2       (that is, <= 1)
```

*Derivation.* At `seq = S` the newest complete buffer is index `(S−1) mod N`.
That index is next written by frame `S−1+N`, which the producer **starts** as
soon as `seq` reaches `S+N−2`. So any larger delta means the copy may have been
overwritten mid-flight. With `N = 3` the consumer tolerates exactly one
intervening publish. It retries up to four times and then returns
`A_FRAME_TAKE_TORN` rather than handing back a possibly-mixed frame.

At a 20 Hz producer and a ~1 ms consumer copy the observed retry rate is ~0.1 %
(93 retries in 8000 reads across 2000 adversarial restart cycles) and the
give-up count is zero.

### Restart and replacement

| Event | Mechanism | Result |
|---|---|---|
| **Producer restarts** | New `instance_id`. The consumer re-reads the header from the *path* whenever no new frame arrives and re-maps on a change. | Follows within one tick (100 ms). |
| **Producer SIGKILLed** | Mapping stays valid; `seq` stops advancing. | Consumer keeps the last good frame, `publish_ms` ages, and it draws `MAP STALE` after 1.5 s. |
| **Producer exits cleanly** | `PRODUCER_LIVE` flag cleared. | Same, plus an explicit signal. |
| **File deleted** | Consumer keeps the orphaned inode but sees no new frames; the next `open()` of the path fails, so it holds the last frame and reports stale. | No crash, no silent freeze. |
| **File externally truncated** | Size is re-verified before every fresh `mmap`; a SIGBUS on an already-mapped region is trapped, the mapping dropped, and the consumer re-attaches. | Survivable. Demonstrated in `test_frame.c`. |
| **Consumer (GlassesUI) restarts** | Fresh attach; `last_seq` starts at 0. | Immediate. |

### Staleness is the consumer's job

`publish_ms` is `CLOCK_MONOTONIC`, which is system-wide on Linux, so producer
and consumer share an epoch. An indicator drawn *inside* the frame cannot report
that frames stopped arriving — that was the pre-fix defect. The shim therefore
draws its own banner over the last frame.

---

## Failure matrix

| Failure | Stock `ar_ldy_gnd` | Stock GlassesUI | Map |
|---|---|---|---|
| Tap cannot attach either ring | unaffected | unaffected | no live CRSF; UDP inputs still work |
| Tap ring full / writer contended | unaffected | unaffected | samples dropped, lap counted |
| Engine not started | unaffected | unaffected | shim shows `MAP ENGINE NOT RUNNING` |
| Engine SIGKILLed | unaffected | unaffected | last frame + `MAP STALE` |
| Engine restarted | unaffected | unaffected | follows the new instance within 100 ms |
| Frame file deleted | unaffected | unaffected | last frame + `MAP STALE` |
| Frame file truncated by a third party | unaffected | **survives** (SIGBUS trapped) | re-attaches |
| Shim cannot resolve Qt symbols | unaffected | unaffected | no overlay, logged |
| `activeWindow()` returns null | unaffected | unaffected | overlay skipped that tick |
| tmpfs full | unaffected | unaffected | ring/frame attach fails, both sides degrade to "not running" |
