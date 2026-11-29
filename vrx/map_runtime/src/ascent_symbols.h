/* ascent_symbols.h — affiliation/dimension classification and symbol style.
 *
 * NOT A MIL-STD-2525 IMPLEMENTATION. This is an affiliation-indicative symbol
 * set: it conveys affiliation and a single battle-dimension letter, and makes
 * no attempt at 2525 function symbology. No part of this package claims 2525
 * compliance. See docs/SYMBOLOGY.md.
 *
 * Fixes carried here from the red-team review (F-COT-3 / P1-4):
 *   - cot_symbol() used FRIENDLY as its fall-through while cot_color() used
 *     UNKNOWN as its fall-through, so 8 of 14 realistic CoT types rendered as
 *     a friendly-shaped frame in unknown-yellow. Shape and colour are now
 *     derived from ONE enum by ONE function, so they cannot diverge.
 *   - Affiliation was taken as "the character after the first hyphen", which
 *     for a non-'a-' type such as the ordinary ATAK point-of-interest marker
 *     b-m-p-s-p-i yielded 'm' and fell through to FRIENDLY. Only 'a-' types
 *     carry an affiliation now; everything else is GENERIC and is drawn with
 *     a deliberately non-military marker.
 *   - SUSPECT was merged into HOSTILE. It is now a distinct, dashed frame.
 *   - JOKER and FAKER were rendered friendly. They are hostile-acting and now
 *     use the hostile frame.
 */
#ifndef ASCENT_SYMBOLS_H
#define ASCENT_SYMBOLS_H
#include "ascent_types.h"

typedef enum {
    A_AFF_GENERIC = 0,   /* type carries no affiliation at all (not an 'a-' type) */
    A_AFF_UNKNOWN,       /* u */
    A_AFF_PENDING,       /* p */
    A_AFF_FRIEND,        /* f */
    A_AFF_ASSUMED,       /* a */
    A_AFF_NEUTRAL,       /* n */
    A_AFF_SUSPECT,       /* s */
    A_AFF_HOSTILE,       /* h */
    A_AFF_JOKER,         /* j */
    A_AFF_FAKER,         /* k */
    A_AFF_NONE,          /* o */
    A_AFF_OTHER,         /* x */
    A_AFF__COUNT
} a_affil;

typedef enum {
    A_SHAPE_CIRCLE = 0,  /* generic, non-military: no affiliation is implied */
    A_SHAPE_RECT,        /* friend / assumed friend                          */
    A_SHAPE_SQUARE,      /* neutral                                          */
    A_SHAPE_DIAMOND,     /* hostile / suspect / joker / faker                */
    A_SHAPE_QUATREFOIL   /* unknown / pending / none / other                 */
} a_shape;

typedef struct {
    a_shape shape;
    au32    color;       /* 0xAARRGGBB */
    au8     dashed;      /* 1 = drawn broken: "not confirmed" */
} a_sym_style;

/* Classify a CoT type string. Never fails; unrecognised input yields
 * A_AFF_GENERIC, which is the safe fallback, not a military frame. */
a_affil a_sym_affil(const char *cot_type);

/* Battle-dimension letter (the character after the second hyphen of an 'a-'
 * type), uppercased. Returns 0 when absent or when the type is not an 'a-'
 * type - the renderer must then draw no dimension cue rather than inventing
 * a '?' glyph inside a frame. */
char a_sym_dimension(const char *cot_type);

/* Single source of truth: shape, colour and dash all come from here. */
a_sym_style a_sym_style_for(a_affil a);

const char *a_sym_affil_name(a_affil a);

/* ---- TAK teams ----------------------------------------------------------
 * A TAK contact that belongs to a team is drawn by ATAK as a filled circle in
 * the TEAM colour, not as a 2525 affiliation frame. The affiliation symbol is
 * for the CoT type; the team is a separate fact carried in Detail.group.name,
 * and a position report from a handset normally has both.
 *
 * PROVENANCE, stated because the two halves differ. The fourteen NAMES are
 * confirmed from ATAK's own `squad_values` array in
 * atak/ATAK/app/src/main/res/values/arrays.xml: White, Yellow, Orange,
 * Magenta, Red, Maroon, Purple, Dark Blue, Blue, Cyan, Teal, Green,
 * Dark Green, Brown. The HEX VALUES are the standard named-colour values for
 * those words and were NOT read out of the ATAK source -- the colour
 * resources are not in colors.xml under those names. The names are what the
 * match keys on, so a wrong shade would draw the right contact in a slightly
 * wrong colour; it cannot put a contact on the wrong team.
 *
 * Returns 1 and writes an 0xAARRGGBB colour when the name is a known team,
 * 0 otherwise. Matching is case-insensitive and ignores spaces, so
 * "Dark Blue", "darkblue" and "DARK BLUE" are one team. */
int a_sym_team_color(const char *team, au32 *out);

#endif
