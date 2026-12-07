// TIA video checks: drives the chip with register writes at chosen CPU cycles
// of chosen lines, the way a 2600 kernel would, and checks where things land
// against documented hardware behaviour.
//
// Timing convention: a write by an instruction
// ending on CPU cycle C of a line (C counted from 1 after WSYNC) takes effect
// at color clock 3C, i.e. pixel 3C - 68.

#include <stdio.h>
#include <stdarg.h>

#include "tia.h"

#define BK  0x02    // background
#define C0  0x44    // player/missile 0
#define C1  0xC6    // player/missile 1
#define CPF 0x88    // playfield and ball

static tia_t* tia;
static int failures, checks;

static void check(bool ok, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char* fmt, ...) {
    checks++;
    if (!ok) {
        failures++;
        va_list ap;
        va_start(ap, fmt);
        printf("FAIL: ");
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
    }
}

// Run to color clock 3C of the current line (the next line if already past)
static void to_cycle(int c) {
    int target = 3 * c;
    int now = tia_hpos(tia);
    int clocks = target >= now ? target - now : TIA_LINE_CLOCKS - now + target;
    tia_run(tia, (uint32_t)clocks);
}

static void write_at(int c, uint8_t reg, uint8_t value) {
    to_cycle(c);
    tia_write(tia, reg, value);
}

// Run to the start of the next line
static void next_line(void) {
    tia_run(tia, (uint32_t)(TIA_LINE_CLOCKS - tia_hpos(tia)));
}

// Start a frame: after this the beam is at the start of line 0
static void begin(void) {
    tia_reset(tia);
    tia_write(tia, TIA_VSYNC, 2);
    next_line();
    tia_write(tia, TIA_VSYNC, 0);
    next_line();
    tia_write(tia, TIA_COLUBK, BK);
    tia_write(tia, TIA_COLUP0, C0);
    tia_write(tia, TIA_COLUP1, C1);
    tia_write(tia, TIA_COLUPF, CPF);
}

// Objects keep drawing a copy they started before a reset, so tests first
// park them at the right edge (reset at cycle 70 of line 0) and work from
// line 1, where nothing has started before the left side of the line
static void park(void) {
    for (uint8_t r = TIA_RESP0; r <= TIA_RESBL; r++) {
        write_at(70, r, 0);
    }
    next_line();
}

// Is the run of 'color' on a line exactly [x, x + width)?
static bool run_at(const uint8_t* fb, int line, uint8_t color, int x, int width) {
    const uint8_t* l = fb + line * TIA_WIDTH;
    if (x > 0 && l[x - 1] == color) return false;
    for (int i = 0; i < width; i++) {
        if (x + i >= TIA_WIDTH || l[x + i] != color) return false;
    }
    return x + width >= TIA_WIDTH || l[x + width] != color;
}

// Finish the frame so its pixels can be read
static const uint8_t* finish(void) {
    while (tia_line(tia) < 20) {
        next_line();
    }
    tia_write(tia, TIA_VSYNC, 2);
    next_line();
    tia_write(tia, TIA_VSYNC, 0);
    next_line();
    return tia_framebuffer(tia);
}

// First and last+1 pixels of 'color' on a line, or -1
static int first_of(const uint8_t* fb, int line, uint8_t color) {
    for (int x = 0; x < TIA_WIDTH; x++) {
        if (fb[line * TIA_WIDTH + x] == color) return x;
    }
    return -1;
}

static int run_of(const uint8_t* fb, int line, uint8_t color, int from) {
    int x = from;
    while (x < TIA_WIDTH && fb[line * TIA_WIDTH + x] == color) x++;
    return x - from;
}

static int count_of(const uint8_t* fb, int line, uint8_t color) {
    int n = 0;
    for (int x = 0; x < TIA_WIDTH; x++) n += fb[line * TIA_WIDTH + x] == color;
    return n;
}

// Reset during HBLANK: players at pixel 3, missiles and ball at 2. Players
// and missiles first appear on the next line, the ball on the same one.
static void test_hblank_reset(void) {
    begin();
    park();
    tia_write(tia, TIA_GRP0, 0xFF);
    write_at(10, TIA_RESP0, 0);         // line 1
    next_line();
    next_line();
    const uint8_t* fb = finish();
    check(count_of(fb, 1, C0) == 0, "RESP0 in HBLANK: drawn on its own line");
    check(run_at(fb, 2, C0, 3, 8), "RESP0 in HBLANK: expected pixels 3-10 (first at %d)",
          first_of(fb, 2, C0));

    begin();
    park();
    write_at(10, TIA_RESM0, 0);         // line 1
    next_line();
    tia_write(tia, TIA_ENAM0, 2);
    next_line();
    fb = finish();
    check(run_at(fb, 2, C0, 2, 1), "RESM0 in HBLANK: expected pixel 2 (first at %d)",
          first_of(fb, 2, C0));

    begin();
    park();
    tia_write(tia, TIA_ENABL, 2);
    write_at(10, TIA_RESBL, 0);         // line 1
    next_line();
    fb = finish();
    check(run_at(fb, 1, CPF, 2, 1), "RESBL in HBLANK: expected pixel 2 on its own line (first at %d)",
          first_of(fb, 1, CPF));
}

// Reset in the visible part of the line: player at 3C - 68 + 5, missile and
// ball a pixel further left; the ball is drawn on its reset line
static void test_visible_reset(void) {
    for (int c = 23; c <= 74; c += 3) {
        int expect = 3 * c - 68 + 5;
        begin();
        park();
        tia_write(tia, TIA_GRP0, 0x80);
        write_at(c, TIA_RESP0, 0);      // line 1
        write_at(c, TIA_RESM1, 0);
        next_line();
        tia_write(tia, TIA_ENAM1, 2);   // line 2: player and missile
        next_line();
        tia_write(tia, TIA_GRP0, 0);    // line 3: ball
        tia_write(tia, TIA_ENAM1, 0);
        tia_write(tia, TIA_ENABL, 2);
        write_at(c, TIA_RESBL, 0);
        next_line();
        const uint8_t* fb = finish();
        if (expect < TIA_WIDTH) {
            check(run_at(fb, 2, C0, expect, 1), "RESP0 at cycle %d: expected %d (first at %d)", c,
                  expect, first_of(fb, 2, C0));
        }
        if (expect - 1 < TIA_WIDTH) {
            check(run_at(fb, 2, C1, expect - 1, 1), "RESM1 at cycle %d: expected %d (first at %d)",
                  c, expect - 1, first_of(fb, 2, C1));
            check(run_at(fb, 3, CPF, expect - 1, 1), "RESBL at cycle %d: expected %d on its own line "
                  "(first at %d)", c, expect - 1, first_of(fb, 3, CPF));
        }
    }
}

// On the line of a RESP, only the extra copies are drawn
static void test_copies(void) {
    begin();
    park();
    tia_write(tia, TIA_NUSIZ0, 3);      // three copies, 16 apart
    // Graphics on from the reset, so the parked player's copies don't show
    write_at(30, TIA_RESP0, 0);
    tia_write(tia, TIA_GRP0, 0x80);
    next_line();
    next_line();
    const uint8_t* fb = finish();
    int x = 3 * 30 - 68 + 5;
    const uint8_t* l1 = fb + TIA_WIDTH;
    const uint8_t* l2 = fb + 2 * TIA_WIDTH;
    check(count_of(fb, 1, C0) == 2 && l1[x + 16] == C0 && l1[x + 32] == C0,
          "NUSIZ 3, RESP line: expected copies at %d and %d only", x + 16, x + 32);
    check(count_of(fb, 2, C0) == 3 && l2[x] == C0 && l2[x + 16] == C0 && l2[x + 32] == C0,
          "NUSIZ 3, next line: expected copies at %d, %d and %d", x, x + 16, x + 32);

    // Double and quad width players start a pixel later
    static const int nusiz[] = { 5, 7 };
    static const int width[] = { 16, 32 };
    for (int i = 0; i < 2; i++) {
        begin();
        park();
        tia_write(tia, TIA_NUSIZ0, (uint8_t)nusiz[i]);
        tia_write(tia, TIA_GRP0, 0xFF);
        write_at(30, TIA_RESP0, 0);
        next_line();
        next_line();
        fb = finish();
        check(run_at(fb, 2, C0, x + 1, width[i]), "NUSIZ %d: expected %d pixels from %d (first at %d)",
              nusiz[i], width[i], x + 1, first_of(fb, 2, C0));
    }
}

// HMOVE right after WSYNC moves each object left by its HMxx value (-8..7)
// and blanks the line's first 8 pixels
static void test_hmove(void) {
    static const uint8_t hm[] = { 0x70, 0x10, 0x00, 0xF0, 0x80 };
    static const int move[] = { 7, 1, 0, -1, -8 };
    for (int i = 0; i < 5; i++) {
        begin();
        park();
        tia_write(tia, TIA_GRP0, 0x80);
        tia_write(tia, TIA_ENABL, 2);
        write_at(40, TIA_RESP0, 0);
        write_at(40, TIA_RESBL, 0);
        next_line();
        tia_write(tia, TIA_HMP0, hm[i]);
        tia_write(tia, TIA_HMBL, hm[i]);
        write_at(3, TIA_HMOVE, 0);
        next_line();
        next_line();
        const uint8_t* fb = finish();
        int before = 3 * 40 - 68 + 5;
        check(run_at(fb, 3, C0, before - move[i], 1), "HMP0 $%02X: expected player at %d (first at %d)",
              hm[i], before - move[i], first_of(fb, 3, C0));
        check(run_at(fb, 3, CPF, before - 1 - move[i], 1), "HMBL $%02X: expected ball at %d (first at %d)",
              hm[i], before - 1 - move[i], first_of(fb, 3, CPF));
        check(run_of(fb, 2, 0, 0) == 8 && fb[2 * TIA_WIDTH + 8] == BK,
              "HMOVE bar: %d black pixels, expected 8", run_of(fb, 2, 0, 0));
        check(fb[3 * TIA_WIDTH] == BK, "HMOVE bar on the following line");
    }

    // HMOVE at cycle 74 gives the motion clocks during the next line's
    // HBLANK, which isn't extended: no bar, and objects move 8 further left
    begin();
    park();
    tia_write(tia, TIA_GRP0, 0x80);
    write_at(40, TIA_RESP0, 0);
    tia_write(tia, TIA_HMP0, 0x30);
    write_at(74, TIA_HMOVE, 0);
    next_line();
    next_line();
    const uint8_t* fb = finish();
    int before = 3 * 40 - 68 + 5;
    check(run_at(fb, 2, C0, before - 11, 1), "HMOVE at cycle 74: expected player at %d (first at %d)",
          before - 11, first_of(fb, 2, C0));
    check(fb[2 * TIA_WIDTH] == BK, "HMOVE at cycle 74: no bar");
}

// Playfield halves, reflection, score mode and priority
static void test_playfield(void) {
    begin();
    tia_write(tia, TIA_PF1, 0x80);      // PF1 bit 7: pixels 16-19
    next_line();
    tia_write(tia, TIA_CTRLPF, 0x01);   // reflect
    next_line();
    tia_write(tia, TIA_CTRLPF, 0x02);   // score
    next_line();
    const uint8_t* fb = finish();
    check(first_of(fb, 0, CPF) == 16 && count_of(fb, 0, CPF) == 8 && fb[96] == CPF,
          "PF1 bit 7: expected pixels 16-19 and 96-99");
    check(fb[TIA_WIDTH + 16] == CPF && fb[TIA_WIDTH + 140] == CPF && fb[TIA_WIDTH + 96] == BK,
          "reflected: expected pixels 16-19 and 140-143");
    check(fb[2 * TIA_WIDTH + 16] == C0 && fb[2 * TIA_WIDTH + 96] == C1,
          "score mode: left half in COLUP0, right in COLUP1");

    // PF0's bits 4-7 are pixels 0-15, PF2's bits 0-7 pixels 48-79
    begin();
    tia_write(tia, TIA_PF0, 0x10);
    tia_write(tia, TIA_PF2, 0x80);
    next_line();
    fb = finish();
    check(fb[0] == CPF && fb[3] == CPF && fb[4] == BK && fb[76] == CPF && fb[75] == BK,
          "PF0 bit 4 / PF2 bit 7: expected pixels 0-3 and 76-79");

    // Players over the playfield, unless CTRLPF bit 2
    for (int pri = 0; pri < 2; pri++) {
        begin();
        park();
        tia_write(tia, TIA_CTRLPF, pri ? 0x04 : 0);
        tia_write(tia, TIA_PF0, 0xF0);
        tia_write(tia, TIA_GRP0, 0xFF);
        write_at(10, TIA_RESP0, 0);
        next_line();
        next_line();
        fb = finish();
        uint8_t want = pri ? CPF : C0;
        check(fb[2 * TIA_WIDTH + 5] == want, "priority %d: pixel 5 is $%02X, expected $%02X", pri,
              fb[2 * TIA_WIDTH + 5], want);
    }
}

// VDELP0: player 0 shows the previous GRP0 until GRP1 is written
static void test_vdel(void) {
    begin();
    park();
    tia_write(tia, TIA_GRP0, 0xFF);
    write_at(10, TIA_RESP0, 0);
    tia_write(tia, TIA_VDELP0, 1);
    tia_write(tia, TIA_GRP1, 0);        // old GRP0 = $FF
    tia_write(tia, TIA_GRP0, 0x00);
    next_line();
    next_line();
    tia_write(tia, TIA_GRP1, 0);        // old GRP0 = $00
    next_line();
    const uint8_t* fb = finish();
    check(count_of(fb, 2, C0) == 8, "VDELP0: old GRP0 shown (%d pixels)", count_of(fb, 2, C0));
    check(count_of(fb, 3, C0) == 0, "VDELP0: GRP1 write copies GRP0 to old");
}

// Collisions latch until CXCLR
static void test_collisions(void) {
    begin();
    park();
    tia_write(tia, TIA_CXCLR, 0);
    tia_write(tia, TIA_GRP0, 0xFF);
    tia_write(tia, TIA_GRP1, 0x01);
    tia_write(tia, TIA_PF0, 0x10);
    tia_write(tia, TIA_ENAM1, 2);
    write_at(10, TIA_RESP0, 0);
    write_at(10, TIA_RESP1, 0);
    write_at(40, TIA_RESM1, 0);
    next_line();
    next_line();
    next_line();
    check(tia_read(tia, TIA_CXPPMM) == 0x80, "P0-P1 collision: CXPPMM $%02X",
          tia_read(tia, TIA_CXPPMM));
    check(tia_read(tia, TIA_CXP0FB) == 0x80, "P0-PF collision: CXP0FB $%02X",
          tia_read(tia, TIA_CXP0FB));
    check(tia_read(tia, TIA_CXP1FB) == 0x00, "P1 (pixel 10) misses PF0 bit 4: CXP1FB $%02X",
          tia_read(tia, TIA_CXP1FB));
    check(tia_read(tia, TIA_CXM1P) == 0x00, "M1 alone: CXM1P $%02X", tia_read(tia, TIA_CXM1P));
    tia_write(tia, TIA_CXCLR, 0);
    check(tia_read(tia, TIA_CXPPMM) == 0, "CXCLR clears");
}

int main(void) {
    tia = tia_create(TIA_CLOCK_NTSC, 44100);
    if (!tia) {
        return 1;
    }
    test_hblank_reset();
    test_visible_reset();
    test_copies();
    test_hmove();
    test_playfield();
    test_vdel();
    test_collisions();
    tia_destroy(tia);
    printf("%d of %d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
