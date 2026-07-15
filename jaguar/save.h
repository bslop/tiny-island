/*
 * save.h - tiny persistence for Tiny Island progression (jaguar/save.c).
 *
 * Stores a small blob (a magic + the per-slot mission-completion bytes) in
 * TINYISLE.SAV on the GameDrive SD. Everything is best-effort and BENIGN on
 * failure: no GameDrive, no card, an unwritable card, or any BIOS error just
 * means progression is RAM-only for the session (never a hang or crash).
 */
#ifndef PLATFORM_JAG_SAVE_H
#define PLATFORM_JAG_SAVE_H

int  save_load(void *buf, int n);        /* 1 if a valid save loaded into buf */
void save_store(const void *buf, int n); /* write buf (best-effort)           */

#endif /* PLATFORM_JAG_SAVE_H */
