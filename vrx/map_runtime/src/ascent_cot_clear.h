/* One-shot CoT clear consumption by the existing map-engine owner.
 * Claim before reading: a concurrent bridge publication must remain pending
 * rather than being unlinked when this older request finishes. No queue,
 * persistence or change to object classification/rebroadcast policy. */
#ifndef ASCENT_COT_CLEAR_H
#define ASCENT_COT_CLEAR_H
#include "ascent_sys.h"
#include "ascent_objects.h"

#ifndef A_COT_CLEAR_PATH
#define A_COT_CLEAR_PATH "/tmp/ascent_cot_clear"
#endif
#define A_COT_CLEAR_CLAIM_PATH A_COT_CLEAR_PATH ".consuming"

/* 0: no request; 1: consumed; -1: claimed but unreadable/invalid.
 * Only the bridge's three complete words are commands. */
static int a_cot_clear_consume(a_objstore *store, au32 *removed)
{
    *removed = 0;
    if (rename(A_COT_CLEAR_PATH, A_COT_CLEAR_CLAIM_PATH) != 0) return 0;
    int fd = open(A_COT_CLEAR_CLAIM_PATH, O_RDONLY, 0);
    if (fd < 0) { unlink(A_COT_CLEAR_CLAIM_PATH); return -1; }
    char word[16];
    assize n = read(fd, word, sizeof word - 1);
    close(fd);
    unlink(A_COT_CLEAR_CLAIM_PATH);
    if (n <= 0) return -1;
    word[n] = 0;
    if (word[n - 1] == '\n') word[--n] = 0;
    a_clear_scope scope;
    if (a_streq(word, "markers")) scope = A_CLEAR_MARKERS;
    else if (a_streq(word, "contacts")) scope = A_CLEAR_CONTACTS;
    else if (a_streq(word, "all")) scope = A_CLEAR_ALL;
    else return -1;
    *removed = a_obj_ext_clear(store, scope);
    return 1;
}
#endif
