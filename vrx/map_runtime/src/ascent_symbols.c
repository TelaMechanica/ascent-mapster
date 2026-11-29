#include "ascent_symbols.h"

a_affil a_sym_affil(const char *t)
{
    if (!t || !t[0]) return A_AFF_GENERIC;
    /* Only the 'a' (atom) type space carries an affiliation field.
     * b- (bits), t- (tasking), r-/y- (reply), c- (capability) do not. */
    if (t[0] != 'a' && t[0] != 'A') return A_AFF_GENERIC;
    if (t[1] != '-' || !t[2])       return A_AFF_GENERIC;
    /* The affiliation must be a single character followed by end-of-string or
     * another hyphen. "a-foo-G" is not an affiliation, it is malformed. */
    if (t[3] && t[3] != '-')        return A_AFF_UNKNOWN;

    char c = t[2];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    switch (c) {
    case 'f': return A_AFF_FRIEND;
    case 'a': return A_AFF_ASSUMED;
    case 'n': return A_AFF_NEUTRAL;
    case 's': return A_AFF_SUSPECT;
    case 'h': return A_AFF_HOSTILE;
    case 'j': return A_AFF_JOKER;
    case 'k': return A_AFF_FAKER;
    case 'u': return A_AFF_UNKNOWN;
    case 'p': return A_AFF_PENDING;
    case 'o': return A_AFF_NONE;
    case 'x': return A_AFF_OTHER;
    default:  return A_AFF_UNKNOWN;   /* an 'a-' type we do not know: unknown,
                                       * explicitly NOT friendly */
    }
}

char a_sym_dimension(const char *t)
{
    if (a_sym_affil(t) == A_AFF_GENERIC) return 0;
    int dash = 0;
    for (int i = 0; t[i]; i++) {
        if (t[i] == '-') {
            if (++dash == 2) {
                char c = t[i + 1];
                if (!c || c == '-') return 0;
                if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
                if (c < 'A' || c > 'Z') return 0;
                return c;
            }
        }
    }
    return 0;
}

a_sym_style a_sym_style_for(a_affil a)
{
    a_sym_style s;
    s.dashed = 0;
    switch (a) {
    case A_AFF_FRIEND:   s.shape = A_SHAPE_RECT;       s.color = 0xFF40A8FF; break;
    case A_AFF_ASSUMED:  s.shape = A_SHAPE_RECT;       s.color = 0xFF40A8FF; s.dashed = 1; break;
    case A_AFF_NEUTRAL:  s.shape = A_SHAPE_SQUARE;     s.color = 0xFF40D060; break;
    case A_AFF_HOSTILE:  s.shape = A_SHAPE_DIAMOND;    s.color = 0xFFFF4040; break;
    case A_AFF_JOKER:    s.shape = A_SHAPE_DIAMOND;    s.color = 0xFFFF4040; s.dashed = 1; break;
    case A_AFF_FAKER:    s.shape = A_SHAPE_DIAMOND;    s.color = 0xFFFF4040; s.dashed = 1; break;
    case A_AFF_SUSPECT:  s.shape = A_SHAPE_DIAMOND;    s.color = 0xFFFF9030; s.dashed = 1; break;
    case A_AFF_UNKNOWN:  s.shape = A_SHAPE_QUATREFOIL; s.color = 0xFFFFD040; break;
    case A_AFF_PENDING:  s.shape = A_SHAPE_QUATREFOIL; s.color = 0xFFFFD040; s.dashed = 1; break;
    case A_AFF_NONE:
    case A_AFF_OTHER:    s.shape = A_SHAPE_QUATREFOIL; s.color = 0xFFC0C0C0; break;
    case A_AFF_GENERIC:
    default:             s.shape = A_SHAPE_CIRCLE;     s.color = 0xFF00E0E0; break;
    }
    return s;
}

const char *a_sym_affil_name(a_affil a)
{
    switch (a) {
    case A_AFF_GENERIC: return "GENERIC";
    case A_AFF_UNKNOWN: return "UNKNOWN";
    case A_AFF_PENDING: return "PENDING";
    case A_AFF_FRIEND:  return "FRIEND";
    case A_AFF_ASSUMED: return "ASSUMED";
    case A_AFF_NEUTRAL: return "NEUTRAL";
    case A_AFF_SUSPECT: return "SUSPECT";
    case A_AFF_HOSTILE: return "HOSTILE";
    case A_AFF_JOKER:   return "JOKER";
    case A_AFF_FAKER:   return "FAKER";
    case A_AFF_NONE:    return "NONE";
    case A_AFF_OTHER:   return "OTHER";
    default:            return "?";
    }
}


/* ---- TAK teams ---------------------------------------------------------- */
/* See ascent_symbols.h for where these names come from and what is and is not
 * confirmed from ATAK source. */
static int team_eq(const char *a, const char *lit)
{
    /* Case-insensitive, and spaces on the input are skipped so "Dark Blue"
     * matches "darkblue". The literal carries no spaces. */
    ausize i = 0, j = 0;
    for (;;) {
        while (a[i] == ' ' || a[i] == '_' || a[i] == '-') i++;
        char c = a[i], d = lit[j];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (!c || !d) return !c && !d;
        if (c != d) return 0;
        i++; j++;
    }
}

int a_sym_team_color(const char *team, au32 *out)
{
    if (!team || !team[0] || !out) return 0;
    static const struct { const char *name; au32 col; } T[] = {
        { "white",     0xFFFFFFFFu },
        { "yellow",    0xFFFFFF00u },
        { "orange",    0xFFFFA500u },
        { "magenta",   0xFFFF00FFu },
        { "red",       0xFFFF0000u },
        { "maroon",    0xFF800000u },
        { "purple",    0xFF800080u },
        { "darkblue",  0xFF000080u },
        { "blue",      0xFF0000FFu },
        { "cyan",      0xFF00FFFFu },
        { "teal",      0xFF008080u },
        { "green",     0xFF00FF00u },
        { "darkgreen", 0xFF006400u },
        { "brown",     0xFFA52A2Au },
    };
    for (ausize i = 0; i < sizeof T / sizeof T[0]; i++)
        if (team_eq(team, T[i].name)) { *out = T[i].col; return 1; }
    /* An unknown team name is NOT given a colour. Inventing one would put a
     * contact on screen in a shade that means something else to the operator;
     * falling back to the 2525 symbol is the honest answer. */
    return 0;
}
