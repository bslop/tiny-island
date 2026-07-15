/* skunkdbg.h - printf-style debugging over the Skunkboard USB console.
 *
 * Ported from a prior hardware-proven Jaguar project. Enabled in Skunkboard
 * builds only: `make NOGD=1` defines SKUNK_CONSOLE and links skunk.s /
 * skunkglue.s (vendored from tursilion/skunk_jcp). Attach
 * the PC console with `jcp -c` (or `jcp -c file.cof` = upload + listen).
 * In GameDrive builds every call compiles to nothing, so callers can be
 * left in place permanently.
 *
 * Skunklib notes: writes poll the EZ-Host across the cart bus and TIME OUT
 * (~ms each) if no console is attached - a skunk build still runs
 * standalone, just marginally slower per print. NOT interrupt-safe: never
 * call from the VI ISR.
 *
 * Toolchain note: our m68k-linux-gnu-gcc emits ELF symbols WITHOUT the
 * leading underscore that an a.out gcc adds implicitly, while the
 * vendored skunkglue.s exports `_skunk_*` labels - so the declarations
 * carry explicit asm() names (same trick audio.c uses for the GD BIOS).
 */
#ifndef SKUNKDBG_H
#define SKUNKDBG_H

#ifdef SKUNK_CONSOLE

void skunk_init(void)           __asm__("_skunk_init");  /* once at boot   */
long skunk_up(void)             __asm__("_skunk_up");    /* console alive? */
void skunk_puts(const char *s)  __asm__("_skunk_puts");  /* raw write      */
void skunk_close(void)          __asm__("_skunk_close");

/* formatted helpers (no stdlib on this target) */
void dbg_str(const char *s);                       /* string + '\n'      */
void dbg_kv(const char *label, long v);            /* "label=dec\n"      */
void dbg_kx(const char *label, unsigned long v);   /* "label=$hex\n"     */

#else

#define skunk_init()     ((void)0)
#define skunk_up()       (0L)
#define skunk_puts(s)    ((void)0)
#define skunk_close()    ((void)0)
#define dbg_str(s)       ((void)0)
#define dbg_kv(l, v)     ((void)0)
#define dbg_kx(l, v)     ((void)0)

#endif /* SKUNK_CONSOLE */

#endif /* SKUNKDBG_H */
