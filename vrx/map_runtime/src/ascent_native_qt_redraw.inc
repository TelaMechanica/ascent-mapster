/* Exact AAPCS64 adaptation for Qt's nontrivial QRegion return in x8.
 * Original QLinuxFbScreen::doRedraw at 0x494968 calls QFbScreen::doRedraw
 * at 0x4fb1e0 with x0=this and the caller's QRegion output in x8, then copies
 * the native base to fb. Replace ONLY that final copy with final composition.
 * Qt constructs the returned region and the original event destroys it once.
 * CPU work memory is never submitted to scanout; native fb ownership stays.
 */
#if !defined(__aarch64__)
#error Native Qt redraw ABI adapter requires AArch64
#endif
extern void ascent_native_base_redraw(void *, void *);
extern void ascent_native_original_redraw(void *, void *);
extern void ascent_native_redraw_entry(void);

__asm__(
    ".text\n"
    ".balign 4\n"
    ".global ascent_native_base_redraw\n"
    ".hidden ascent_native_base_redraw\n"
    ".type ascent_native_base_redraw,%function\n"
    "ascent_native_base_redraw:\n"
    "mov x8,x1\n"
    "movz x16,#0xb1e0\n"
    "movk x16,#0x4f,lsl #16\n"
    "br x16\n"
    ".size ascent_native_base_redraw,.-ascent_native_base_redraw\n"
    ".global ascent_native_original_redraw\n"
    ".hidden ascent_native_original_redraw\n"
    ".type ascent_native_original_redraw,%function\n"
    "ascent_native_original_redraw:\n"
    "mov x8,x1\n"
    "movz x16,#0x4968\n"
    "movk x16,#0x49,lsl #16\n"
    "br x16\n"
    ".size ascent_native_original_redraw,.-ascent_native_original_redraw\n"
    ".global ascent_native_redraw_entry\n"
    ".hidden ascent_native_redraw_entry\n"
    ".type ascent_native_redraw_entry,%function\n"
    "ascent_native_redraw_entry:\n"
    "mov x1,x8\n"
    "b ascent_native_redraw_c\n"
    ".size ascent_native_redraw_entry,.-ascent_native_redraw_entry\n");

__attribute__((used,visibility("hidden")))
void *ascent_native_redraw_c(void *screen,void *region_result)
{
    a_argb_view base,fb;
    if (!native_views(screen,&base,&fb)) {
        ascent_native_original_redraw(screen,region_result);
        return region_result;
    }
    ascent_native_base_redraw(screen,region_result);
    if (!native_views(screen,&base,&fb)) {
        dprintf(logfd,"NATIVE_REDRAW_FATAL image contract changed during native composition\n");
        _exit(126); /* bounded bench watchdog restores untouched native UI */
    }
    native_force_full_present=1;
    frames_tick(screen);
    native_force_full_present=0;
    static unsigned redraws;
    if (++redraws<=4)
        dprintf(logfd,"NATIVE_COMPOSE_REDRAW=%u tid=%ld region_result=%lx\n",
                redraws,syscall(SYS_gettid),(uintptr_t)region_result);
    return region_result;
}
