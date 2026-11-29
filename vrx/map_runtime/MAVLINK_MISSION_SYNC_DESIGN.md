# Active MAVLink mission synchronisation — implementation specification

**Status: SPECIFICATION ONLY. Not implemented in this package.**
This build observes mission traffic passively and **never transmits.**

---

## 0. The decision this specification forces

Today the engine's import table contains no `sendto`, `connect`, `send` or
`sendmsg`, and `BUILD_ALL.sh` **fails the build** if one appears. That single
fact is the strongest safety property the package has: the engine is
*structurally* incapable of putting a byte on the network or reaching the AR8030
RPC.

Active mission sync deletes that property. Nothing else in this document matters
as much. Before any of it is written, the following must be decided and recorded:

1. The capability check in `BUILD_ALL.sh` must be **narrowed, not removed** — it
   should continue to forbid `connect`, `send`, `sendmsg` and every `ioctl`/`tc*`
   function, and permit `sendto` **only** in the engine, only when built with
   `-DASCENT_MISSION_SYNC`.
2. Transmission must be a **compile-time opt-in**, so a build without the flag
   is provably identical in capability to this one.
3. `PROVEN_STATE.md` must be updated to say the engine can now transmit.

---

## 1. Why passive observation is not enough

Recorded here because it is the justification for the whole feature:

* `MISSION_ITEM_INT` is only transmitted during an explicit download or upload
  transaction. In steady flight **no mission item is broadcast at all.** An
  engine that starts after the GCS downloaded the mission sees nothing, forever.
* There is no way to learn that a mission was *shortened*. Passive observation
  can add and update items; it cannot know that item 12 no longer exists.
  `MISSION_CLEAR_ALL` is observed today, but a GCS that uploads a shorter
  mission does not send it.
* There is no way to distinguish "the mission is empty" from "no mission traffic
  has been seen yet". On a moving map those are very different statements.

## 2. Scope

**In:** discovering the autopilot, downloading the full mission, keeping it
current, and replacing the displayed mission atomically.

**Out:** uploading, clearing, or modifying a mission. The VRX is a **display**.
It must never be able to alter what the aircraft will fly. This is not a
simplification for later — it is a permanent constraint, and the implementation
should make an upload structurally impossible (do not implement
`MISSION_WRITE_PARTIAL_LIST`, `MISSION_ITEM` transmission, or `MISSION_ACK`
generation beyond the read protocol's requirement).

## 3. Identity

### 3.1 Discovering the autopilot

Listen for `HEARTBEAT` (id 0, already decoded). Select a peer where
`autopilot != MAV_AUTOPILOT_INVALID (8)` and
`type` is a vehicle type, not `MAV_TYPE_GCS (6)`. Record `(sysid, compid)` and
the source address.

If more than one candidate appears, **do not guess.** Prefer
`compid == MAV_COMP_ID_AUTOPILOT1 (1)`; if still ambiguous, pick the
lowest `sysid`, log every candidate, and expose the choice in the statistics
line. Ambiguity on a shared bus is a real condition, not an error.

Re-arm discovery if no `HEARTBEAT` from the selected peer for 5 s.

### 3.2 Our own identity

The engine must transmit as a distinct component that cannot be mistaken for the
GCS or the autopilot.

* `sysid` = the autopilot's `sysid` (we are part of that vehicle's system).
* `compid` = `MAV_COMP_ID_ONBOARD_COMPUTER (191)`, or a value the operator
  configures. **Never `1` (autopilot) and never `190`/`MAV_COMP_ID_MISSIONPLANNER`.**
* Make it configurable via `ASCENT_MAV_COMPID` and log it at startup. A collision
  with a real component is a flight-safety event, not a bug.

## 4. The download transaction

Standard MAVLink mission protocol, read side only.

```
  engine                                  autopilot
    |  MISSION_REQUEST_LIST (43)              |   mission_type=0
    |---------------------------------------->|
    |                MISSION_COUNT (44)       |   count=N
    |<----------------------------------------|
    |  MISSION_REQUEST_INT (51)  seq=0        |
    |---------------------------------------->|
    |            MISSION_ITEM_INT (73) seq=0  |
    |<----------------------------------------|
    |                  ... seq=1..N-1 ...     |
    |  MISSION_ACK (47) type=MAV_MISSION_ACCEPTED
    |---------------------------------------->|
```

**Use `MISSION_REQUEST_INT` (51), never `MISSION_REQUEST` (40).** The float
variant is deprecated and loses precision at the 1e-7 scale.

### 4.1 State machine

| State | Enter on | Send | Await | Timeout | On timeout |
|---|---|---|---|---|---|
| `IDLE` | start, or a completed download | — | — | — | — |
| `WANT_LIST` | refresh trigger | `MISSION_REQUEST_LIST` | `MISSION_COUNT` | 1000 ms | retry, max 5, then `BACKOFF` |
| `WANT_ITEM(k)` | count received, or item k−1 received | `MISSION_REQUEST_INT(k)` | `MISSION_ITEM_INT` with `seq == k` | 1000 ms | retry **that item**, max 5, then `BACKOFF` |
| `DONE` | item N−1 received | `MISSION_ACK` | — | — | commit, → `IDLE` |
| `BACKOFF` | retries exhausted | — | — | 30 s | → `WANT_LIST` |

Timings follow the MAVLink mission protocol's recommendations. **Only ever have
one request outstanding.** Do not pipeline; the protocol is not specified for it
and autopilots vary.

### 4.2 Rules the implementation must not get wrong

* An item whose `seq` is not the one requested is **ignored, not stored**. It is
  a duplicate of an earlier retry.
* Restarting from `MISSION_COUNT` mid-download discards the partial set.
* `mission_type` must be echoed in every request and checked on every reply.
  This build only ever requests type 0 (mission); fence and rally are out of
  scope and must continue to be rejected.
* A `MISSION_COUNT` of 0 is a valid answer meaning "no mission". It must commit
  an *empty* mission, not leave the previous one displayed.
* Cap `N` at `A_MISSION_CAP` (64). If the autopilot reports more, download the
  first 64, set an overflow flag, and **display it** — silently showing a
  truncated mission is the failure mode this whole pass exists to eliminate.

## 5. Refresh policy

Downloading a mission on a loop is traffic on a bus shared with the flight
controller. Trigger a refresh only on:

1. Startup, once the autopilot is discovered.
2. A `MISSION_CURRENT (42)` whose `seq` exceeds the highest sequence we hold —
   proof our copy is stale.
3. An observed `MISSION_ACK` from *another* component, which means a GCS just
   finished writing a mission.
4. An observed `MISSION_COUNT` that disagrees with our item count.
5. A manual trigger.
6. A slow heartbeat: no more than once every 60 s, and **only when the vehicle
   is not armed**, if arming state is available from `HEARTBEAT.base_mode`.

Never refresh faster than once per 10 s under any combination of triggers.

## 6. Atomic replacement

The object store already has this. `a_obj_mission_begin(expected, now)` opens a
staging generation, items land in it, and `a_obj_mission_commit()` swaps it in
and bumps `mission_generation`. The displayed mission never shows a half-downloaded
state.

Active sync should use exactly that, with one change: today
`a_obj_mission_tick()` commits a partial set after a 10 s timeout, which is right
for passive observation (it is all we will ever get). Under active sync a
timeout is a **failed transaction**, so:

* call `a_obj_mission_abort()` instead, keeping the previous mission displayed;
* surface the failure — the map should say the mission is stale rather than
  silently showing an old one.

Gate the difference on `ASCENT_MISSION_SYNC` so passive builds keep the current
behaviour.

## 7. GCS coexistence

The engine will be one of several components on the bus.

* Requesting a mission list while a GCS is mid-transaction can confuse some
  autopilot implementations. **Suppress our own download for 5 s after observing
  any mission-protocol message not addressed to us.**
* Never send `MISSION_ACK` for a transaction we did not initiate.
* Never answer a `MISSION_REQUEST_LIST` from anyone. We are not a mission source.
* Honour `target_system`/`target_component` on receive: ignore replies not
  addressed to our `(sysid, compid)`.

## 8. Not interfering with flight-control traffic

* Our transmit rate is bounded by construction: at most one outstanding request,
  at most one retry per second, at most 64 + 2 messages per download, at most
  one download per 10 s. Worst case ≈ 66 small messages per 10 s.
* Add a hard token-bucket limiter (e.g. 20 messages/s) as a second line of
  defence, so a state-machine bug cannot become a flood.
* Never transmit while `BACKOFF`.
* If the transport is shared with the RF link, the operator must be able to
  disable transmission entirely at runtime (`ASCENT_MAV_TX=0`) without rebuilding.

## 9. Prerequisites — fix these first

From `REDTEAM_FINDINGS_RESOLUTION.md`, in order:

1. **P1-5, CRC validation** — done. Without it the engine would act on forged
   `MISSION_COUNT` **and reply to forged requests**, injecting traffic onto a bus
   shared with the flight controller. This is the one that actually matters.
2. **P0-3, v2 zero-trimming** — done. Without it the download stalls on the first
   trimmed item and retries forever.
3. **P1-3, partitioning and capacity** — done.
4. **F-MAV-3, command and mission_type filtering** — done.
5. **Verify `CRC_EXTRA` against the airframe's dialect** — `BENCH_TEST_PLAN.md`
   step B4. Still open. Do not enable transmission until it passes, because a
   wrong table means we would never accept a reply and would retry forever.

## 10. Testing

Extend `tests/` before writing the implementation:

* A **simulated autopilot** in the test harness that speaks the protocol,
  including: a slow responder, a dropped item, a duplicate item, an out-of-order
  item, a count of 0, a count above capacity, and mid-transaction abandonment.
* Assert **exactly** which bytes the engine transmits in each state; a transmit
  test that only checks the receive side is worthless here.
* Assert the token bucket holds under a state-machine fault injection.
* Assert that a build **without** `-DASCENT_MISSION_SYNC` still has no `sendto`
  in its import table — that is the capability regression test.
