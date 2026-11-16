#ifndef DVD_PCI_H
#define DVD_PCI_H

#include <stdint.h>

/* The highlight information (HLI) of a navigation pack's PCI packet: the buttons of a menu or
   of an interactive title. Layout from the DVD-Video information pages (pci_pkt). */

#define DVD_MAX_BUTTONS 36

typedef struct dvd_button {
    int x0, y0, x1, y1;        /* rectangle on the video picture, inclusive */
    int scheme;                /* colour scheme 1..3, 0 for none */
    int auto_action;           /* runs its command as soon as it is highlighted */
    int up, down, left, right; /* buttons to move to, 1-based */
    uint8_t cmd[8];
} dvd_button;

typedef struct dvd_hli {
    int status;                /* 0 none, 1 new, 2 as the previous VOBU, 3 as the previous but new commands */
    uint32_t start, end;       /* hli_s_ptm, hli_e_ptm (90 kHz, the stream's clock) */
    uint32_t select_end;       /* btn_sl_e_ptm: no more input after this */
    int first, count;          /* btn_sn (first button number, usually 1), btn_ns */
    int force_select, force_action;
    uint8_t sel_color[3][4], sel_alpha[3][4];   /* per scheme: colour numbers and alpha for codes 0..3 */
    uint8_t act_color[3][4], act_alpha[3][4];
    dvd_button button[DVD_MAX_BUTTONS];
} dvd_hli;

/* Parses the PCI of a navigation pack sector. Returns 1 with *out when the pack has highlight
   information (status != 0), 0 when it has none, -1 when the sector is not a navigation pack. */
int dvd_pci_parse(const uint8_t *sector, dvd_hli *out);   /* one 2048-byte sector */

#endif
