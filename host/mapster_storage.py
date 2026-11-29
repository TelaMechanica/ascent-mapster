"""Where MAPSTER's tiles go on a receiver, and when they must not go anywhere.

MEASURED ON HARDWARE, 2026-10-10, both platforms:

                        MAX HF                  Industrial Gnd485
  root filesystem       ubifs rw, 36.1 MB free  squashfs READ-ONLY
  writable store        the rootfs itself       /usrdata, 6.2 MB free
  SD slot               two controllers         one free slot
  SD card present       see below               yes, 29.1 GB
  SD mount point        /usrdata/record exists  /usrdata/record, vendor-mounted

THE "MAX SLOT EMPTY" ROW ABOVE IS SUPERSEDED. It read "SD slot: two
controllers, empty / SD card present: no", measured on the bench MAX on
2026-10-10. Later the same day the user stated a card IS in that unit. Which
is true at any moment is not something this file can know, and that is the
whole reason the bridge decides per deploy rather than from a table: a card
goes in and comes out, and a constant recording its absence would be wrong
within the hour -- as this one was. Recorded rather than quietly overwritten,
because a measurement that went stale this fast is itself the argument for
runtime detection.

BOTH PLATFORMS ALREADY USE /usrdata/record FOR THE CARD. On the Industrial the
vendor's own /usrdata/run.sh mounts it there at line 242; on the MAX the
directory is present and waiting. That is the convention to build on rather than
invent one beside it.

THE CARD IS THE DEFAULT AND LOCAL IS THE FALLBACK -- and as of 2026-10-10 the
runtime bridge does this itself, per deploy, rather than it being a host-side
preference: see store_root()/use_sd() in ascent_runtime_bridge. A card is
detected by st_dev differing from "/" (the directory exists on a MAX with an
empty slot, so its presence proves nothing) plus a free-space floor.

THE CARD IS THE DEFAULT AND LOCAL IS THE EXCEPTION. 29 GB takes any tileset;
36 MB takes a small one; 6.2 MB takes none. So a destination is CHOSEN from what
is actually mounted and free, and a tileset that does not fit is refused BEFORE
anything is transferred -- a half-written tileset is a map with holes in it, and
the operator finds out at the point where they needed the map.

THE CARD IS REMOVABLE AND IS vfat. Tiles are fine there: they are data, they are
replaceable, and losing them empties the map rather than breaking the widget.
Executable code and credentials are NOT fine there -- vfat carries no permission
bits, and a pulled card must not take the widget or the receiver's access with
it. So code stays in local storage and only tiles follow the card.
"""

from __future__ import annotations

#: Where a mounted card appears on both platforms.
SD_MOUNT = "/usrdata/record"

#: Everything this application puts on a receiver lives under one directory, so
#: removal is one path and an operator can see what we added.
SUBDIR = "ascent/mapster"

#: Below this, a store is treated as unusable for tiles. A tileset that cannot
#: fit leaves a map with holes, discovered when the map is needed.
MIN_USABLE_BYTES = 32 * 1024 * 1024

#: Kept free so filling the card cannot wedge the receiver's own writes.
HEADROOM_BYTES = 8 * 1024 * 1024


# --------------------------------------------------------------------------- #
# WHICH RECEIVERS CANNOT HOLD A MAP WITHOUT A CARD
#
# This is not a preference, it is arithmetic. Measured 2026-10-10:
#
#   MAX HF             ubifs rw rootfs, 36.1 MB free   a small tileset fits
#   Industrial Gnd485  squashfs READ-ONLY rootfs,
#                      /usrdata with 6.2 MB free       nothing fits
#
# 6.2 MB holds no tileset at all, so on that family a card is not the better
# option -- it is the only one, and saying so before a transfer is the whole
# point. A deploy that gets most of the way there and stops leaves a map with
# holes in it, found at the moment somebody needed the map.
#
# SAME SHAPE AS NETRUNNER'S RADIO GATE, deliberately. The family table is a
# PRIOR and the receiver's own filesystem outranks it: a unit that reports a
# usable local store is believed over this table, because the filesystem is the
# thing in front of us and the name is a guess about it.
# --------------------------------------------------------------------------- #

#: Substring, matched case-insensitively against the raw command-60 identity.
SD_REQUIRED_BY_FAMILY = (
    ("gnd", True),      # Industrial Gnd485: squashfs root, 6.2 MB writable
    ("max", False),     # ubifs rw rootfs with room for a small tileset
    ("pro", False),
)


def sd_required_for(device_name: str | None) -> bool | None:
    """Does this family need a card before a map can be deployed?

    None means UNKNOWN -- an identity we do not recognise. Unknown is not
    permission and it is not a refusal either: the caller asks the receiver
    what it actually has rather than guessing from a name.
    """
    if not device_name:
        return None
    low = str(device_name).lower()
    for frag, verdict in SD_REQUIRED_BY_FAMILY:
        if frag in low:
            return verdict
    return None


class SdCardRequired(Exception):
    """Raised when this receiver cannot hold a map in its own storage.

    Distinct from NoRoomForTiles on purpose. "This map is too big for the space
    you have" is answered by building a smaller area; "this receiver has no
    usable storage of its own" is answered by putting a card in, and nothing
    else. A single error for both would send an operator to shrink a tileset
    that was never going to fit at any size.
    """

    def __init__(self, message: str, *, device_name=None, local_free_bytes=None):
        super().__init__(message)
        self.device_name = device_name
        self.local_free_bytes = local_free_bytes


def require_card_if_needed(stores, device_name=None):
    """Refuse BEFORE a transfer when no card is present and none can be done without.

    `stores` is what the receiver reported. A removable store present and
    usable settles it whatever the family table says.
    """
    for s in stores:
        if s.get("removable") and int(s.get("free_bytes") or 0) >= MIN_USABLE_BYTES:
            return                                   # a card is in: nothing to say

    local = [int(s.get("free_bytes") or 0) for s in stores if not s.get("removable")]
    best = max(local) if local else 0

    # The receiver outranks the table, in both directions.
    if best >= MIN_USABLE_BYTES:
        return
    needs = sd_required_for(device_name)
    if needs is False and best > 0:
        return

    where = f"{best // (1024 * 1024)} MB" if local else "no writable storage"
    raise SdCardRequired(
        f"This receiver has {where} of its own and no SD card is mounted at "
        f"{SD_MOUNT}. Insert a card and deploy again; a map cannot be held in "
        f"storage this small, at any tileset size.",
        device_name=device_name, local_free_bytes=best)


class NoRoomForTiles(Exception):
    """Raised instead of transferring a tileset that cannot fit."""

    def __init__(self, message: str, *, needed: int, stores: list):
        super().__init__(message)
        self.needed = needed
        self.stores = stores


def tile_root(store_mount: str) -> str:
    return f"{store_mount.rstrip('/')}/{SUBDIR}/tiles"


def choose_store(stores, needed_bytes: int, *, prefer: str | None = None):
    """Pick where a tileset of `needed_bytes` goes.

    `stores` is what the receiver reported: a list of
    ``{"mount": str, "free_bytes": int, "removable": bool}``.

    Order: an explicit choice, then the card, then local. A store is only
    offered if the tileset fits with headroom left over.
    """
    usable = [s for s in stores
              if int(s.get("free_bytes") or 0) >= needed_bytes + HEADROOM_BYTES
              and int(s.get("free_bytes") or 0) >= MIN_USABLE_BYTES]

    if prefer:
        for s in usable:
            if s.get("mount") == prefer:
                return s
        raise NoRoomForTiles(
            f"{prefer} does not have room for this map.",
            needed=needed_bytes, stores=stores)

    # The card first, because it is the one with room on every unit that has it.
    for s in usable:
        if s.get("removable"):
            return s
    if usable:
        return usable[0]

    raise NoRoomForTiles(
        "No storage on this receiver has room for this map. Insert an SD card, "
        "or choose a smaller area.",
        needed=needed_bytes, stores=stores)


def describe(store: dict) -> str:
    """One sentence an operator can act on."""
    mount = store.get("mount", "?")
    free_mb = int(store.get("free_bytes") or 0) // (1024 * 1024)
    where = "the SD card" if store.get("removable") else "the receiver's own storage"
    note = ("" if store.get("removable")
            else " Removing the card is not a risk here, but space is tighter.")
    return f"Map tiles go to {where} ({mount}), {free_mb} MB free.{note}"
