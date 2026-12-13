// dot_tiles.cpp - see dot_tiles.h.
#include "dot_tiles.h"

#include <Preferences.h>
#include <cstdio>

namespace {

const char *const NS = "argustiles";

// The live slot choices (see DOT_TILE_SLOTS for the index meaning).
DotTileKind s_slot[DOT_TILE_SLOTS] = {};   // all DOT_TILE_NONE

// A stored byte from an older/newer firmware could be anything; coerce unknown
// values to NONE so the face never indexes past its table.
DotTileKind sane(uint8_t v)
{
    return (v < DOT_TILE__COUNT) ? (DotTileKind)v : DOT_TILE_NONE;
}

// "slot0".."slot4" - slot0/slot1 are the keys the two-slot firmware used.
void slot_key(char *buf, size_t n, int s) { snprintf(buf, n, "slot%d", s); }

void persist()
{
    Preferences p;
    if (!p.begin(NS, false)) return;
    char k[8];
    for (int s = 0; s < DOT_TILE_SLOTS; s++) {
        slot_key(k, sizeof k, s);
        p.putUChar(k, (uint8_t)s_slot[s]);
    }
    p.end();
}

}  // namespace

void dot_tiles_boot_restore()
{
    Preferences p;
    if (!p.begin(NS, true)) return;
    char k[8];
    for (int s = 0; s < DOT_TILE_SLOTS; s++) {
        slot_key(k, sizeof k, s);
        s_slot[s] = sane(p.getUChar(k, DOT_TILE_NONE));
    }
    p.end();
}

DotTileKind dot_tiles_get(int slot)
{
    if (slot < 0 || slot >= DOT_TILE_SLOTS) return DOT_TILE_NONE;
    return s_slot[slot];
}

void dot_tiles_set(int slot, DotTileKind kind)
{
    if (slot < 0 || slot >= DOT_TILE_SLOTS) return;
    if (kind >= DOT_TILE__COUNT) kind = DOT_TILE_NONE;

    // Exclusivity: the same indicator must not show in two slots at once.
    if (kind != DOT_TILE_NONE)
        for (int i = 0; i < DOT_TILE_SLOTS; i++)
            if (i != slot && s_slot[i] == kind) s_slot[i] = DOT_TILE_NONE;

    s_slot[slot] = kind;
    persist();
}
