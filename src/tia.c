// Atari TIA emulation: video (playfield, two players, two missiles, ball,
// collisions, HMOVE), input ports and sound. Runs one color clock at a time.
// See tia/README.md for the model and its timing conventions.

#include "tia.h"

#include <stdlib.h>
#include <string.h>

// Objects, in the order of their HMxx and RESxx registers
enum { OBJ_P0, OBJ_P1, OBJ_M0, OBJ_M1, OBJ_BL, OBJ_COUNT };

// Pixel mask bits: which objects are on at a pixel
#define BIT_P0  0x01
#define BIT_P1  0x02
#define BIT_M0  0x04
#define BIT_M1  0x08
#define BIT_BL  0x10
#define BIT_PF  0x20

// Position counters run 0-159, one step per motion clock. An object starts
// drawing a fixed number of motion clocks after its counter reaches START
// (or START + 16/32/64 for player and missile copies). RESxx loads the
// counter with RESET_VISIBLE or RESET_HBLANK, which doesn't count as reaching
// START, so a reset never starts the main copy on the line it happens (the
// ball is the exception). With the delays below, a reset at visible pixel x
// puts a player at x + 5 and a missile at x + 4; one in HBLANK puts them at
// 3 and 2.
#define POS_START           156
#define POS_RESET_VISIBLE   156
#define POS_RESET_HBLANK    158

// Motion clocks from START to the first pixel: players, wide players
// (double and quad size), missiles and the ball
#define DELAY_PLAYER        5
#define DELAY_PLAYER_WIDE   6
#define DELAY_MISSILE       4
#define DELAY_BALL          4

// render value when an object isn't drawing
#define RENDER_IDLE         127

// Delayed writes: color clocks from the write until it takes effect
#define DELAY_HMOVE         6
#define DELAYED_MAX         16

// Audio: two audio clocks per line
#define AUDIO_CLOCK_HPOS_A  0
#define AUDIO_CLOCK_HPOS_B  114
#define AUDIO_LEVEL         1024    // output per volume step
#define SAMPLE_QUEUE_SIZE   16384

typedef struct {
    uint8_t pos;        // position counter, 0-159
    int8_t render;      // motion clocks since the drawing copy's pixel 0, or RENDER_IDLE
    uint8_t width;      // pixels in the copy being drawn
    uint8_t hm_clocks;  // extra motion clocks an HMOVE gives: (HMxx >> 4) ^ 8
    bool moving;        // still receiving HMOVE clocks
} object_t;

typedef struct {
    uint8_t audc, audf, audv;
    uint8_t div_max;    // divider period in audio clocks (0 = stopped)
    uint8_t div_count;
    uint8_t p4, p5;     // positions in the 4- and 5-bit poly sequences
    uint16_t poly9;     // 9-bit LFSR
    uint8_t out;        // output bit
} audio_channel_t;

typedef struct {
    uint8_t address, value, delay;
} delayed_write_t;

struct tia {
    // Beam
    int hpos;               // color clock in the line, 0-227
    int line;               // line in the frame being drawn
    uint64_t clock;         // color clocks since reset
    bool hmove_blank;       // an HMOVE has extended this line's HBLANK by 8 pixels
    bool wsync;
    bool frame_end_pending; // VSYNC turned off: the frame ends with this line

    // Registers
    uint8_t vsync, vblank;
    uint8_t nusiz[2];
    uint8_t colup[2], colupf, colubk;
    uint8_t ctrlpf;
    uint8_t refp[2];
    uint8_t pf0, pf1, pf2;
    uint32_t pf_pattern;    // 20 playfield bits, leftmost pixel in bit 0
    uint8_t grp_new[2], grp_old[2];
    uint8_t enam[2];
    uint8_t enabl_new, enabl_old;
    uint8_t vdelp[2], vdelbl;
    uint8_t resmp[2];
    uint16_t collisions;

    object_t obj[OBJ_COUNT];

    // HMOVE in progress: a 4-bit counter steps every 4 color clocks, and
    // each object gets a motion clock per step until it reaches hm_clocks
    bool hmove_active;
    int hmove_count;

    // Playfield bit sampled at each 4-pixel boundary
    bool pf_bit;

    delayed_write_t delayed[DELAYED_MAX];
    int delayed_count;

    // Inputs
    bool fire[2];           // currently pressed
    bool fire_latch[2];     // latched press (VBLANK bit 6 mode)
    int pot_lines[4];       // charge time in lines, < 0 = disconnected
    uint64_t dump_release;  // clock when VBLANK bit 7 last cleared

    // Video output. The framebuffers, sample queue, mutes and rates belong to
    // the host's output: reset and state loads leave them alone.
    uint8_t* framebuffer[2];
    int back;               // index of the buffer being drawn
    uint32_t frame_count;
    int frame_lines;

    // Audio
    audio_channel_t chan[2];
    uint8_t mute;
    uint8_t level_override;     // channels whose output the host sets
    int override_level[2];      // in 1/TIA_FINE_STEP volume steps
    uint32_t clock_hz;
    uint32_t sample_rate;
    uint32_t sample_phase;  // in units of 1 / (clock_hz * sample_rate) s
    uint64_t sample_acc;    // level * weight so far for the current sample
    int level;              // current mixed output
    int16_t* queue;         // SAMPLE_QUEUE_SIZE samples
    int queue_read, queue_count;
    uint8_t* scope;         // TIA_SCOPE_LEN per channel
    int scope_pos;          // next entry written
};

typedef struct {
    uint8_t* framebuffer[2];
    int16_t* queue;
    int queue_read, queue_count;
    uint8_t* scope;
    int scope_pos;
    uint8_t mute;
    uint8_t level_override;
    int override_level[2];
    uint32_t clock_hz, sample_rate;
} output_t;

static output_t get_output(const tia_t* tia) {
    output_t o = {
        { tia->framebuffer[0], tia->framebuffer[1] },
        tia->queue, tia->queue_read, tia->queue_count,
        tia->scope, tia->scope_pos,
        tia->mute, tia->level_override,
        { tia->override_level[0], tia->override_level[1] },
        tia->clock_hz, tia->sample_rate
    };
    return o;
}

static void put_output(tia_t* tia, const output_t* o) {
    tia->framebuffer[0] = o->framebuffer[0];
    tia->framebuffer[1] = o->framebuffer[1];
    tia->queue = o->queue;
    tia->queue_read = o->queue_read;
    tia->queue_count = o->queue_count;
    tia->scope = o->scope;
    tia->scope_pos = o->scope_pos;
    tia->mute = o->mute;
    tia->level_override = o->level_override;
    tia->override_level[0] = o->override_level[0];
    tia->override_level[1] = o->override_level[1];
    tia->clock_hz = o->clock_hz;
    tia->sample_rate = o->sample_rate;
}

// ---------------------------------------------------------------------------
// Tables

// 4- and 5-bit poly sequences as the TIA produces them: bit i = step i
static uint16_t poly4_bits;
static uint32_t poly5_bits;

// Divide-by-31 pattern, indexed by the poly5 position: 13 clocks one way and
// 18 the other
static const uint32_t div31_bits = (1u << 1) | (1u << 19);

// Collision latch bits for each combination of objects on a pixel. Read
// register r returns bits 2r+1 and 2r in its D7 and D6.
static uint16_t collision_table[64];

static bool tables_ready;

static void init_tables(void) {
    if (tables_ready) {
        return;
    }

    // poly4: x^4 + x + 1 shifting right, output inverted
    unsigned s = 0x4;
    poly4_bits = 0;
    for (int i = 0; i < 15; i++) {
        poly4_bits |= (uint16_t)(((s & 1) ^ 1) << i);
        unsigned fb = (s ^ (s >> 3)) & 1;
        s = (s >> 1) | (fb << 3);
    }

    // poly5: x^5 + x^3 + 1 shifting right
    s = 0x14;
    poly5_bits = 0;
    for (int i = 0; i < 31; i++) {
        poly5_bits |= (uint32_t)(s & 1) << i;
        unsigned fb = (s ^ (s >> 2)) & 1;
        s = (s >> 1) | (fb << 4);
    }

    for (int m = 0; m < 64; m++) {
        uint16_t c = 0;
        #define PAIR(a, b, bit) if ((m & (a)) && (m & (b))) c |= (uint16_t)(1u << (bit))
        PAIR(BIT_M0, BIT_P0, 0);  PAIR(BIT_M0, BIT_P1, 1);   // CXM0P
        PAIR(BIT_M1, BIT_P1, 2);  PAIR(BIT_M1, BIT_P0, 3);   // CXM1P
        PAIR(BIT_P0, BIT_BL, 4);  PAIR(BIT_P0, BIT_PF, 5);   // CXP0FB
        PAIR(BIT_P1, BIT_BL, 6);  PAIR(BIT_P1, BIT_PF, 7);   // CXP1FB
        PAIR(BIT_M0, BIT_BL, 8);  PAIR(BIT_M0, BIT_PF, 9);   // CXM0FB
        PAIR(BIT_M1, BIT_BL, 10); PAIR(BIT_M1, BIT_PF, 11);  // CXM1FB
                                  PAIR(BIT_BL, BIT_PF, 13);  // CXBLPF
        PAIR(BIT_M0, BIT_M1, 14); PAIR(BIT_P0, BIT_P1, 15);  // CXPPMM
        #undef PAIR
        collision_table[m] = c;
    }

    tables_ready = true;
}

// Copy start offsets from NUSIZ bits 0-2, as a bit mask: bit 0 = the main
// copy (counter at START), bit 1 = +16, bit 2 = +32, bit 3 = +64
static const uint8_t copy_mask[8] = {
    0x1, 0x3, 0x5, 0x7, 0x9, 0x1, 0xD, 0x1
};

// Player pixel size from NUSIZ bits 0-2
static const uint8_t player_scale[8] = { 1, 1, 1, 1, 1, 2, 1, 4 };

// Does the counter value start a copy for this NUSIZ?
static inline bool copy_starts(uint8_t nusiz, uint8_t pos) {
    uint8_t mask = copy_mask[nusiz & 7];
    switch (pos) {
        case POS_START:                return mask & 0x1;
        case (POS_START + 16) % 160:   return mask & 0x2;
        case (POS_START + 32) % 160:   return mask & 0x4;
        case (POS_START + 64) % 160:   return mask & 0x8;
        default:                       return false;
    }
}

// ---------------------------------------------------------------------------
// Objects

static int player_delay(const tia_t* tia, int p) {
    return player_scale[tia->nusiz[p] & 7] > 1 ? DELAY_PLAYER_WIDE : DELAY_PLAYER;
}

static int object_delay(const tia_t* tia, int o) {
    switch (o) {
        case OBJ_P0: return player_delay(tia, 0);
        case OBJ_P1: return player_delay(tia, 1);
        case OBJ_BL: return DELAY_BALL;
        default:     return DELAY_MISSILE;
    }
}

static int object_width(const tia_t* tia, int o) {
    switch (o) {
        case OBJ_P0: return 8 * player_scale[tia->nusiz[0] & 7];
        case OBJ_P1: return 8 * player_scale[tia->nusiz[1] & 7];
        case OBJ_M0: return 1 << ((tia->nusiz[0] >> 4) & 3);
        case OBJ_M1: return 1 << ((tia->nusiz[1] >> 4) & 3);
        default:     return 1 << ((tia->ctrlpf >> 4) & 3);
    }
}

// One motion clock: advance the drawing copy, then the counter, starting a
// copy where the counter decodes one
static inline void object_clock(tia_t* tia, int o) {
    object_t* ob = &tia->obj[o];
    if (ob->render != RENDER_IDLE) {
        ob->render++;
        if (ob->render >= ob->width) {
            ob->render = RENDER_IDLE;
        }
    }
    ob->pos = ob->pos == 159 ? 0 : ob->pos + 1;

    bool start;
    if (o == OBJ_BL) {
        start = ob->pos == POS_START;
    } else {
        start = copy_starts(tia->nusiz[o & 1], ob->pos);
    }
    if (start) {
        ob->render = (int8_t)-object_delay(tia, o);
        ob->width = (uint8_t)object_width(tia, o);
    }
}

// Lock a missile to the middle of its player (RESMPx): the missile starts
// drawing 'center' pixels after the player's first pixel
static void lock_missile(tia_t* tia, int p) {
    int scale = player_scale[tia->nusiz[p] & 7];
    int center = scale == 4 ? 10 : scale == 2 ? 6 : 3;
    int offset = player_delay(tia, p) - DELAY_MISSILE + center;
    tia->obj[OBJ_M0 + p].pos = (uint8_t)((tia->obj[OBJ_P0 + p].pos + 160 - offset) % 160);
}

static bool in_hblank(const tia_t* tia) {
    return tia->hpos < TIA_HBLANK_CLOCKS + (tia->hmove_blank ? 8 : 0);
}

static void reset_object(tia_t* tia, int o) {
    object_t* ob = &tia->obj[o];
    ob->pos = in_hblank(tia) ? POS_RESET_HBLANK : POS_RESET_VISIBLE;
    if (o == OBJ_BL) {
        // The ball starts drawing straight away
        ob->render = (int8_t)(-DELAY_BALL + (ob->pos - POS_START));
        ob->width = (uint8_t)object_width(tia, o);
    }
}

// ---------------------------------------------------------------------------
// Playfield

static void update_pf_pattern(tia_t* tia) {
    uint32_t p = 0;
    for (int i = 0; i < 4; i++) {           // PF0 bits 4-7
        p |= (uint32_t)((tia->pf0 >> (4 + i)) & 1) << i;
    }
    for (int i = 0; i < 8; i++) {           // PF1 bits 7-0
        p |= (uint32_t)((tia->pf1 >> (7 - i)) & 1) << (4 + i);
    }
    for (int i = 0; i < 8; i++) {           // PF2 bits 0-7
        p |= (uint32_t)((tia->pf2 >> i) & 1) << (12 + i);
    }
    tia->pf_pattern = p;
}

static bool pf_sample(const tia_t* tia, int x) {
    int i = x >> 2;
    if (i >= 20) {
        i = (tia->ctrlpf & 1) ? 39 - i : i - 20;
    }
    return (tia->pf_pattern >> i) & 1;
}

// ---------------------------------------------------------------------------
// Audio

static void audio_update_divider(audio_channel_t* ch) {
    uint8_t div;
    if ((ch->audc & 0x0F) == 0) {
        div = 0;        // AUDC 0: output held high
        ch->out = 1;
    } else {
        div = (uint8_t)((ch->audf & 0x1F) + 1);
        if ((ch->audc & 0x0C) == 0x0C) {
            div *= 3;   // AUDC 12-15: divide by 3 first
        }
    }
    if (div != ch->div_max) {
        ch->div_max = div;
        // Let a running divider finish its count, unless it was stopped or is stopping
        if (ch->div_count == 0 || div == 0) {
            ch->div_count = div;
        }
    }
}

static void audio_clock_channel(audio_channel_t* ch) {
    if (ch->div_count > 1) {
        ch->div_count--;
        return;
    }
    if (ch->div_count == 0) {
        return;
    }
    ch->div_count = ch->div_max;

    ch->p5 = ch->p5 == 30 ? 0 : ch->p5 + 1;

    // AUDC bits 0-1 gate the clock: always, by divide-by-31, or by poly5
    uint8_t c = ch->audc & 0x0F;
    bool clock;
    if (!(c & 0x02)) {
        clock = true;
    } else if (!(c & 0x01)) {
        clock = (div31_bits >> ch->p5) & 1;
    } else {
        clock = (poly5_bits >> ch->p5) & 1;
    }
    if (!clock) {
        return;
    }

    // Bits 2-3 pick the output: pure tone, poly5 / poly9, or poly4
    if (c & 0x04) {
        ch->out ^= 1;
    } else if (c & 0x08) {
        if (c == 0x08) {
            unsigned fb = (ch->poly9 ^ (ch->poly9 >> 4)) & 1;
            ch->poly9 = (uint16_t)((ch->poly9 >> 1) | (fb << 8));
            ch->out = ch->poly9 & 1;
        } else {
            ch->out = (poly5_bits >> ch->p5) & 1;
        }
    } else {
        ch->p4 = ch->p4 == 14 ? 0 : ch->p4 + 1;
        ch->out = (poly4_bits >> ch->p4) & 1;
    }
}

static void audio_update_level(tia_t* tia) {
    int level = 0;
    for (int i = 0; i < 2; i++) {
        const audio_channel_t* ch = &tia->chan[i];
        if (tia->mute & (1 << i)) {
            continue;
        }
        if (tia->level_override & (1 << i)) {
            level += tia->override_level[i];
        } else if (ch->out) {
            level += (ch->audv & 0x0F) * TIA_FINE_STEP;
        }
    }
    tia->level = level * (AUDIO_LEVEL / TIA_FINE_STEP);
}

static void audio_scope_record(tia_t* tia) {
    for (int i = 0; i < 2; i++) {
        const audio_channel_t* ch = &tia->chan[i];
        uint8_t v = ch->out ? (ch->audv & 0x0F) : 0;
        if (tia->level_override & (1 << i)) {
            v = (uint8_t)((tia->override_level[i] + TIA_FINE_STEP / 2) / TIA_FINE_STEP);
        }
        tia->scope[i * TIA_SCOPE_LEN + tia->scope_pos] = v;
    }
    tia->scope_pos = (tia->scope_pos + 1) % TIA_SCOPE_LEN;
}

static void queue_sample(tia_t* tia, int16_t s) {
    if (tia->queue_count == SAMPLE_QUEUE_SIZE) {
        // Full: drop the oldest
        tia->queue_read = (tia->queue_read + 1) % SAMPLE_QUEUE_SIZE;
        tia->queue_count--;
    }
    tia->queue[(tia->queue_read + tia->queue_count) % SAMPLE_QUEUE_SIZE] = s;
    tia->queue_count++;
}

// Box filter: each color clock adds the level weighted by sample_rate; a
// sample spans clock_hz of weight
static inline void audio_accumulate(tia_t* tia) {
    tia->sample_phase += tia->sample_rate;
    if (tia->sample_phase < tia->clock_hz) {
        tia->sample_acc += (uint64_t)tia->level * tia->sample_rate;
        return;
    }
    uint32_t over = tia->sample_phase - tia->clock_hz;
    tia->sample_phase = over;
    tia->sample_acc += (uint64_t)tia->level * (tia->sample_rate - over);
    queue_sample(tia, (int16_t)(tia->sample_acc / tia->clock_hz));
    tia->sample_acc = (uint64_t)tia->level * over;
}

// ---------------------------------------------------------------------------
// Register writes

static void apply_write(tia_t* tia, uint8_t address, uint8_t value) {
    switch (address) {
        case TIA_VSYNC:
            if ((tia->vsync & 0x02) && !(value & 0x02)) {
                tia->frame_end_pending = true;
            }
            tia->vsync = value;
            break;
        case TIA_VBLANK:
            if ((tia->vblank & 0x80) && !(value & 0x80)) {
                tia->dump_release = tia->clock;
            }
            if (!(value & 0x40)) {
                tia->fire_latch[0] = tia->fire_latch[1] = false;
            } else if (!(tia->vblank & 0x40)) {
                tia->fire_latch[0] = tia->fire[0];
                tia->fire_latch[1] = tia->fire[1];
            }
            tia->vblank = value;
            break;
        case TIA_WSYNC:
            tia->wsync = true;
            break;
        case TIA_RSYNC:
            // Restart the line counter: the line ends 3 clocks later
            tia->hpos = TIA_LINE_CLOCKS - 3;
            break;
        case TIA_NUSIZ0:
        case TIA_NUSIZ1:
            tia->nusiz[address - TIA_NUSIZ0] = value;
            break;
        case TIA_COLUP0:
        case TIA_COLUP1:
            tia->colup[address - TIA_COLUP0] = value & 0xFE;
            break;
        case TIA_COLUPF: tia->colupf = value & 0xFE; break;
        case TIA_COLUBK: tia->colubk = value & 0xFE; break;
        case TIA_CTRLPF: tia->ctrlpf = value; break;
        case TIA_REFP0:
        case TIA_REFP1:
            tia->refp[address - TIA_REFP0] = value & 0x08;
            break;
        case TIA_PF0: tia->pf0 = value; update_pf_pattern(tia); break;
        case TIA_PF1: tia->pf1 = value; update_pf_pattern(tia); break;
        case TIA_PF2: tia->pf2 = value; update_pf_pattern(tia); break;
        case TIA_RESP0:
        case TIA_RESP1:
        case TIA_RESM0:
        case TIA_RESM1:
        case TIA_RESBL:
            reset_object(tia, address - TIA_RESP0);
            break;
        case TIA_AUDC0:
        case TIA_AUDC1: {
            audio_channel_t* ch = &tia->chan[address - TIA_AUDC0];
            ch->audc = value & 0x0F;
            audio_update_divider(ch);
            audio_update_level(tia);
            break;
        }
        case TIA_AUDF0:
        case TIA_AUDF1: {
            audio_channel_t* ch = &tia->chan[address - TIA_AUDF0];
            ch->audf = value & 0x1F;
            audio_update_divider(ch);
            break;
        }
        case TIA_AUDV0:
        case TIA_AUDV1:
            tia->chan[address - TIA_AUDV0].audv = value & 0x0F;
            audio_update_level(tia);
            break;
        case TIA_GRP0:
            tia->grp_new[0] = value;
            tia->grp_old[1] = tia->grp_new[1];
            break;
        case TIA_GRP1:
            tia->grp_new[1] = value;
            tia->grp_old[0] = tia->grp_new[0];
            tia->enabl_old = tia->enabl_new;
            break;
        case TIA_ENAM0:
        case TIA_ENAM1:
            tia->enam[address - TIA_ENAM0] = value & 0x02;
            break;
        case TIA_ENABL:
            tia->enabl_new = value & 0x02;
            break;
        case TIA_HMP0:
        case TIA_HMP1:
        case TIA_HMM0:
        case TIA_HMM1:
        case TIA_HMBL:
            tia->obj[address - TIA_HMP0].hm_clocks = (uint8_t)(((value >> 4) ^ 8) & 0x0F);
            break;
        case TIA_VDELP0:
        case TIA_VDELP1:
            tia->vdelp[address - TIA_VDELP0] = value & 0x01;
            break;
        case TIA_VDELBL: tia->vdelbl = value & 0x01; break;
        case TIA_RESMP0:
        case TIA_RESMP1: {
            int p = address - TIA_RESMP0;
            tia->resmp[p] = value & 0x02;
            if (tia->resmp[p]) {
                lock_missile(tia, p);
            }
            break;
        }
        case TIA_HMOVE:
            // Delayed: start the motion clocks
            tia->hmove_active = true;
            tia->hmove_count = 0;
            for (int o = 0; o < OBJ_COUNT; o++) {
                tia->obj[o].moving = true;
            }
            break;
        case TIA_HMCLR:
            for (int o = 0; o < OBJ_COUNT; o++) {
                tia->obj[o].hm_clocks = 8;
            }
            break;
        case TIA_CXCLR:
            tia->collisions = 0;
            break;
        default:
            break;
    }
}

static void delay_write(tia_t* tia, uint8_t address, uint8_t value, uint8_t delay) {
    if (tia->delayed_count == DELAYED_MAX) {
        // Shouldn't happen: no more than a few writes are ever in flight
        apply_write(tia, address, value);
        return;
    }
    delayed_write_t* d = &tia->delayed[tia->delayed_count++];
    d->address = address;
    d->value = value;
    d->delay = delay;
}

void tia_write(tia_t* tia, uint8_t address, uint8_t value) {
    address &= 0x3F;
    if (address == TIA_HMOVE) {
        // The extended HBLANK (the "HMOVE bar") applies to the line being
        // drawn, until the next line starts
        tia->hmove_blank = true;
        delay_write(tia, address, value, DELAY_HMOVE);
        return;
    }
    apply_write(tia, address, value);
}

// ---------------------------------------------------------------------------
// Reads

uint8_t tia_read(tia_t* tia, uint8_t address) {
    address &= 0x0F;
    if (address < 8) {
        return (uint8_t)(((tia->collisions >> (2 * address)) & 3) << 6);
    }
    switch (address) {
        case TIA_INPT0:
        case TIA_INPT1:
        case TIA_INPT2:
        case TIA_INPT3: {
            int lines = tia->pot_lines[address - TIA_INPT0];
            if ((tia->vblank & 0x80) || lines < 0) {
                return 0x00;
            }
            uint64_t charged = (uint64_t)lines * TIA_LINE_CLOCKS;
            return tia->clock - tia->dump_release >= charged ? 0x80 : 0x00;
        }
        case TIA_INPT4:
        case TIA_INPT5: {
            int p = address - TIA_INPT4;
            bool pressed = tia->fire[p] || ((tia->vblank & 0x40) && tia->fire_latch[p]);
            return pressed ? 0x00 : 0x80;
        }
        default:
            return 0x00;
    }
}

// ---------------------------------------------------------------------------
// Clocking

static void end_frame(tia_t* tia) {
    // Clear what this frame didn't draw, then show it
    uint8_t* fb = tia->framebuffer[tia->back];
    if (tia->line < TIA_MAX_LINES) {
        memset(fb + tia->line * TIA_WIDTH, 0, (size_t)(TIA_MAX_LINES - tia->line) * TIA_WIDTH);
    }
    tia->frame_lines = tia->line;
    tia->back ^= 1;
    tia->frame_count++;
    tia->line = 0;
}

static void end_line(tia_t* tia) {
    tia->hpos = 0;
    tia->hmove_blank = false;
    tia->line++;
    if (tia->frame_end_pending || tia->line >= TIA_LINES_NO_VSYNC) {
        tia->frame_end_pending = false;
        end_frame(tia);
    }
}

// HMOVE motion clocks, on every 4th color clock while one is in progress.
// Objects only take them during HBLANK.
static void hmove_step(tia_t* tia) {
    bool any = false;
    bool hblank = in_hblank(tia);
    for (int o = 0; o < OBJ_COUNT; o++) {
        object_t* ob = &tia->obj[o];
        if (!ob->moving) {
            continue;
        }
        if (tia->hmove_count == ob->hm_clocks) {
            ob->moving = false;
            continue;
        }
        any = true;
        if (hblank) {
            object_clock(tia, o);
            if (o < 2 && tia->resmp[o]) {
                lock_missile(tia, o);
            }
        }
    }
    tia->hmove_count++;
    if (!any || tia->hmove_count > 15) {
        tia->hmove_active = false;
    }
}

static inline uint8_t player_pixel(const tia_t* tia, int p) {
    const object_t* ob = &tia->obj[OBJ_P0 + p];
    if (ob->render < 0 || ob->render == RENDER_IDLE) {
        return 0;
    }
    int scale = player_scale[tia->nusiz[p] & 7];
    int bit = ob->render / scale;
    if (bit > 7) {
        return 0;   // NUSIZ narrowed mid-copy: past the graphics, but the copy runs its old width
    }
    uint8_t g = tia->vdelp[p] ? tia->grp_old[p] : tia->grp_new[p];
    uint8_t mask = tia->refp[p] ? (uint8_t)(1 << bit) : (uint8_t)(0x80 >> bit);
    return g & mask;
}

static inline bool drawing(const object_t* ob) {
    return ob->render >= 0 && ob->render != RENDER_IDLE;
}

// One visible pixel: work out what's there, record collisions, output a
// color, and clock the objects
static void draw_pixel(tia_t* tia) {
    int x = tia->hpos - TIA_HBLANK_CLOCKS;

    if ((x & 3) == 0) {
        tia->pf_bit = pf_sample(tia, x);
    }

    unsigned mask = tia->pf_bit ? BIT_PF : 0;
    if (player_pixel(tia, 0)) mask |= BIT_P0;
    if (player_pixel(tia, 1)) mask |= BIT_P1;
    if (drawing(&tia->obj[OBJ_M0]) && tia->enam[0] && !tia->resmp[0]) mask |= BIT_M0;
    if (drawing(&tia->obj[OBJ_M1]) && tia->enam[1] && !tia->resmp[1]) mask |= BIT_M1;
    if (drawing(&tia->obj[OBJ_BL]) && (tia->vdelbl ? tia->enabl_old : tia->enabl_new)) mask |= BIT_BL;

    tia->collisions |= collision_table[mask];

    if (tia->line < TIA_MAX_LINES) {
        uint8_t color;
        if ((tia->vblank & 0x02) || (tia->vsync & 0x02)) {
            color = 0;
        } else {
            bool priority = tia->ctrlpf & 0x04;
            // Score mode colors the playfield like the players, left and right
            uint8_t pf_color = tia->colupf;
            if ((tia->ctrlpf & 0x02) && !priority) {
                pf_color = x < 80 ? tia->colup[0] : tia->colup[1];
            }
            if (priority && (mask & BIT_PF)) {
                color = pf_color;
            } else if (priority && (mask & BIT_BL)) {
                color = tia->colupf;
            } else if (mask & (BIT_P0 | BIT_M0)) {
                color = tia->colup[0];
            } else if (mask & (BIT_P1 | BIT_M1)) {
                color = tia->colup[1];
            } else if (mask & BIT_PF) {
                color = pf_color;
            } else if (mask & BIT_BL) {
                color = tia->colupf;
            } else {
                color = tia->colubk;
            }
        }
        tia->framebuffer[tia->back][tia->line * TIA_WIDTH + x] = color;
    }

    for (int o = 0; o < OBJ_COUNT; o++) {
        object_clock(tia, o);
    }
    for (int p = 0; p < 2; p++) {
        if (tia->resmp[p]) {
            lock_missile(tia, p);
        }
    }
}

static void clock_once(tia_t* tia) {
    if (tia->hmove_active && (tia->hpos & 3) == 0) {
        hmove_step(tia);
    }

    if (!in_hblank(tia)) {
        draw_pixel(tia);
    } else if (tia->hpos >= TIA_HBLANK_CLOCKS && tia->line < TIA_MAX_LINES) {
        // The HMOVE bar: the first 8 pixels stay blank
        tia->framebuffer[tia->back][tia->line * TIA_WIDTH + tia->hpos - TIA_HBLANK_CLOCKS] = 0;
    }

    if (tia->hpos == AUDIO_CLOCK_HPOS_A || tia->hpos == AUDIO_CLOCK_HPOS_B) {
        audio_clock_channel(&tia->chan[0]);
        audio_clock_channel(&tia->chan[1]);
        audio_update_level(tia);
        audio_scope_record(tia);
    }
    audio_accumulate(tia);

    // Writes waiting a clock or more take effect after this one
    if (tia->delayed_count) {
        int kept = 0;
        for (int i = 0; i < tia->delayed_count; i++) {
            delayed_write_t d = tia->delayed[i];
            if (--d.delay == 0) {
                apply_write(tia, d.address, d.value);
            } else {
                tia->delayed[kept++] = d;
            }
        }
        tia->delayed_count = kept;
    }

    tia->clock++;
    if (++tia->hpos == TIA_LINE_CLOCKS) {
        end_line(tia);
    }
}

void tia_run(tia_t* tia, uint32_t clocks) {
    while (clocks--) {
        clock_once(tia);
    }
}

bool tia_take_wsync(tia_t* tia) {
    bool w = tia->wsync;
    tia->wsync = false;
    return w;
}

int tia_clocks_to_line_end(const tia_t* tia) {
    return tia->hpos == 0 ? 0 : TIA_LINE_CLOCKS - tia->hpos;
}

int tia_hpos(const tia_t* tia) { return tia->hpos; }
int tia_line(const tia_t* tia) { return tia->line; }

// ---------------------------------------------------------------------------
// Frames

uint32_t tia_frame_count(const tia_t* tia) { return tia->frame_count; }
int tia_frame_lines(const tia_t* tia) { return tia->frame_lines; }

const uint8_t* tia_framebuffer(const tia_t* tia) {
    return tia->framebuffer[tia->back ^ 1];
}

// ---------------------------------------------------------------------------
// Inputs

void tia_set_fire(tia_t* tia, int player, bool pressed) {
    if (player < 0 || player > 1) {
        return;
    }
    tia->fire[player] = pressed;
    if (pressed && (tia->vblank & 0x40)) {
        tia->fire_latch[player] = true;
    }
}

void tia_set_pot(tia_t* tia, int pot, int charge_lines) {
    if (pot >= 0 && pot < 4) {
        tia->pot_lines[pot] = charge_lines;
    }
}

// ---------------------------------------------------------------------------
// Audio output

int tia_take_samples(tia_t* tia, int16_t* buffer, int max_samples) {
    int n = tia->queue_count < max_samples ? tia->queue_count : max_samples;
    for (int i = 0; i < n; i++) {
        buffer[i] = tia->queue[tia->queue_read];
        tia->queue_read = (tia->queue_read + 1) % SAMPLE_QUEUE_SIZE;
    }
    tia->queue_count -= n;
    return n;
}

int tia_samples_queued(const tia_t* tia) {
    return tia->queue_count;
}

void tia_set_audio_mute(tia_t* tia, uint8_t mask) {
    tia->mute = mask & 3;
    audio_update_level(tia);
}

void tia_set_audio_level(tia_t* tia, int channel, int level) {
    channel &= 1;
    if (level < 0) {
        tia->level_override &= (uint8_t)~(1 << channel);
    } else {
        tia->level_override |= (uint8_t)(1 << channel);
        tia->override_level[channel] = level > 15 * TIA_FINE_STEP ? 15 * TIA_FINE_STEP : level;
    }
    audio_update_level(tia);
}

void tia_audio_regs(const tia_t* tia, int channel, uint8_t* audc, uint8_t* audf,
                    uint8_t* audv) {
    const audio_channel_t* ch = &tia->chan[channel & 1];
    if (audc) *audc = ch->audc;
    if (audf) *audf = ch->audf;
    if (audv) *audv = ch->audv;
}

int tia_audio_scope(const tia_t* tia, int channel, uint8_t* trace, int count) {
    if (count > TIA_SCOPE_LEN) {
        count = TIA_SCOPE_LEN;
    }
    const uint8_t* s = tia->scope + (channel & 1) * TIA_SCOPE_LEN;
    int pos = (tia->scope_pos - count + TIA_SCOPE_LEN) % TIA_SCOPE_LEN;
    for (int i = 0; i < count; i++) {
        trace[i] = s[pos];
        pos = (pos + 1) % TIA_SCOPE_LEN;
    }
    return count;
}

int tia_audio_period(uint8_t audc, uint8_t audf) {
    // Divider periods for the waveform to repeat, by AUDC (see
    // audio_clock_channel): bits 0-1 gate the clock (always, 2 in 31, or 16
    // in 31 by poly5) and bits 2-3 pick the output
    static const int16_t steps[16] = {
        0, 15, 465, 465, 2, 2, 31, 31, 511, 31, 31, 0, 2, 2, 31, 31
    };
    int c = audc & 0x0F;
    int div = (audf & 0x1F) + 1;
    if ((c & 0x0C) == 0x0C) {
        div *= 3;
    }
    return steps[c] * div;
}

// ---------------------------------------------------------------------------
// Lifetime

tia_t* tia_create(uint32_t clock_hz, uint32_t sample_rate) {
    init_tables();
    tia_t* tia = calloc(1, sizeof(tia_t));
    if (!tia) {
        return NULL;
    }
    tia->framebuffer[0] = calloc(TIA_WIDTH * TIA_MAX_LINES, 1);
    tia->framebuffer[1] = calloc(TIA_WIDTH * TIA_MAX_LINES, 1);
    tia->queue = calloc(SAMPLE_QUEUE_SIZE, sizeof(int16_t));
    tia->scope = calloc(2 * TIA_SCOPE_LEN, 1);
    if (!tia->framebuffer[0] || !tia->framebuffer[1] || !tia->queue || !tia->scope) {
        tia_destroy(tia);
        return NULL;
    }
    tia->clock_hz = clock_hz ? clock_hz : TIA_CLOCK_NTSC;
    tia->sample_rate = sample_rate ? sample_rate : 44100;
    tia_reset(tia);
    return tia;
}

void tia_destroy(tia_t* tia) {
    if (tia) {
        free(tia->framebuffer[0]);
        free(tia->framebuffer[1]);
        free(tia->queue);
        free(tia->scope);
        free(tia);
    }
}

void tia_set_sample_rate(tia_t* tia, uint32_t sample_rate) {
    if (sample_rate) {
        tia->sample_rate = sample_rate;
        tia->sample_phase = 0;
        tia->sample_acc = 0;
    }
}

void tia_reset(tia_t* tia) {
    output_t out = get_output(tia);
    memset(tia, 0, sizeof(*tia));
    put_output(tia, &out);
    tia->queue_read = tia->queue_count = 0;
    memset(tia->framebuffer[0], 0, TIA_WIDTH * TIA_MAX_LINES);
    memset(tia->framebuffer[1], 0, TIA_WIDTH * TIA_MAX_LINES);

    for (int o = 0; o < OBJ_COUNT; o++) {
        tia->obj[o].render = RENDER_IDLE;
        tia->obj[o].hm_clocks = 8;
    }
    for (int i = 0; i < 2; i++) {
        tia->chan[i].poly9 = 0x1FF;
        tia->chan[i].out = 1;   // AUDC 0 holds the output high
    }
}

// ---------------------------------------------------------------------------
// Save states
//
// The chip's registers and counters, plus the first line of the frame being
// drawn: a host that stops at the end of a frame may already have run a few
// clocks of the next one (all in HBLANK on the 2600, but the HMOVE bar
// reaches into the line).

typedef struct {
    tia_t chip;
    uint8_t line0[TIA_WIDTH];
} tia_state_t;

size_t tia_state_size(void) {
    return sizeof(tia_state_t);
}

void tia_save_state(const tia_t* tia, void* state) {
    tia_state_t* s = state;
    s->chip = *tia;
    memcpy(s->line0, tia->framebuffer[tia->back], TIA_WIDTH);
}

void tia_load_state(tia_t* tia, const void* state) {
    const tia_state_t* s = state;
    output_t out = get_output(tia);
    *tia = s->chip;
    put_output(tia, &out);
    memcpy(tia->framebuffer[tia->back], s->line0, TIA_WIDTH);
    audio_update_level(tia);    // with the current mutes
}
