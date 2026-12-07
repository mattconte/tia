#ifndef TIA_H
#define TIA_H

// Atari TIA (Television Interface Adaptor), the Atari 2600's video, sound and
// input chip. See tia/README.md.

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Write registers (address bits A5-A0)
#define TIA_VSYNC   0x00
#define TIA_VBLANK  0x01
#define TIA_WSYNC   0x02
#define TIA_RSYNC   0x03
#define TIA_NUSIZ0  0x04
#define TIA_NUSIZ1  0x05
#define TIA_COLUP0  0x06
#define TIA_COLUP1  0x07
#define TIA_COLUPF  0x08
#define TIA_COLUBK  0x09
#define TIA_CTRLPF  0x0A
#define TIA_REFP0   0x0B
#define TIA_REFP1   0x0C
#define TIA_PF0     0x0D
#define TIA_PF1     0x0E
#define TIA_PF2     0x0F
#define TIA_RESP0   0x10
#define TIA_RESP1   0x11
#define TIA_RESM0   0x12
#define TIA_RESM1   0x13
#define TIA_RESBL   0x14
#define TIA_AUDC0   0x15
#define TIA_AUDC1   0x16
#define TIA_AUDF0   0x17
#define TIA_AUDF1   0x18
#define TIA_AUDV0   0x19
#define TIA_AUDV1   0x1A
#define TIA_GRP0    0x1B
#define TIA_GRP1    0x1C
#define TIA_ENAM0   0x1D
#define TIA_ENAM1   0x1E
#define TIA_ENABL   0x1F
#define TIA_HMP0    0x20
#define TIA_HMP1    0x21
#define TIA_HMM0    0x22
#define TIA_HMM1    0x23
#define TIA_HMBL    0x24
#define TIA_VDELP0  0x25
#define TIA_VDELP1  0x26
#define TIA_VDELBL  0x27
#define TIA_RESMP0  0x28
#define TIA_RESMP1  0x29
#define TIA_HMOVE   0x2A
#define TIA_HMCLR   0x2B
#define TIA_CXCLR   0x2C

// Read registers (address bits A3-A0). Only bits 7 and 6 are driven.
#define TIA_CXM0P   0x00
#define TIA_CXM1P   0x01
#define TIA_CXP0FB  0x02
#define TIA_CXP1FB  0x03
#define TIA_CXM0FB  0x04
#define TIA_CXM1FB  0x05
#define TIA_CXBLPF  0x06
#define TIA_CXPPMM  0x07
#define TIA_INPT0   0x08
#define TIA_INPT1   0x09
#define TIA_INPT2   0x0A
#define TIA_INPT3   0x0B
#define TIA_INPT4   0x0C
#define TIA_INPT5   0x0D

// Timing, in color clocks
#define TIA_LINE_CLOCKS     228     // per scanline (76 CPU cycles)
#define TIA_HBLANK_CLOCKS   68      // horizontal blank at the start of each line
#define TIA_WIDTH           160     // visible pixels per line

// The framebuffer holds up to this many lines from the start of a frame
#define TIA_MAX_LINES       320

// A frame with no VSYNC is cut off after this many lines
#define TIA_LINES_NO_VSYNC  400

// Color clock rates (the 2600's CPU runs at a third of these)
#define TIA_CLOCK_NTSC      3579545
#define TIA_CLOCK_PAL       3546894

// TV standards, for palettes
typedef enum {
    TIA_NTSC,
    TIA_PAL,
    TIA_SECAM
} tia_standard_t;

// Chip state; opaque
typedef struct tia tia_t;

// Create/destroy. clock_hz is the color clock rate (TIA_CLOCK_NTSC or
// TIA_CLOCK_PAL), used to convert to the audio sample rate.
tia_t* tia_create(uint32_t clock_hz, uint32_t sample_rate);
void tia_destroy(tia_t* tia);

// Power-on state: registers clear, beam at the start of a line and frame.
// Collisions, audio dividers and input settings are cleared too.
void tia_reset(tia_t* tia);

// Change the output sample rate
void tia_set_sample_rate(tia_t* tia, uint32_t sample_rate);

// Advance the chip by color clocks (three per CPU cycle): draws pixels,
// generates sound and applies delayed register writes.
void tia_run(tia_t* tia, uint32_t clocks);

// Register access at the current color clock. Reads return bits 7 and 6;
// on the 2600 the other bits are whatever was last on the data bus.
uint8_t tia_read(tia_t* tia, uint8_t address);
void tia_write(tia_t* tia, uint8_t address, uint8_t value);

// A write to WSYNC halts the CPU until the start of the next line. Returns
// true once after such a write (and clears it); the host should then run
// the chip tia_clocks_to_line_end() clocks with the CPU stopped.
bool tia_take_wsync(tia_t* tia);
int tia_clocks_to_line_end(const tia_t* tia);

// Beam position: color clock within the line (0-227, 0-67 in HBLANK) and
// line within the frame being drawn
int tia_hpos(const tia_t* tia);
int tia_line(const tia_t* tia);

// Video output. A frame ends when VSYNC turns off (or after
// TIA_LINES_NO_VSYNC lines without one), and the next frame's line 0 is the
// line after that. Each completed frame increments tia_frame_count; its
// pixels stay available from tia_framebuffer until the next one completes.
// Pixels are TIA color values (bit 0 clear; 0 also during blanking), one byte
// each, TIA_WIDTH per line, TIA_MAX_LINES lines; map them through a palette.
uint32_t tia_frame_count(const tia_t* tia);
const uint8_t* tia_framebuffer(const tia_t* tia);
int tia_frame_lines(const tia_t* tia);  // lines in the last completed frame

// 256-entry 0xAARRGGBB palettes indexed by color value (odd entries repeat
// the even ones)
const uint32_t* tia_palette(tia_standard_t standard);

// Inputs. Fire buttons (INPT4/5): pressed reads 0 in bit 7; with VBLANK bit 6
// set, a press latches until bit 6 is cleared. Paddle/pot inputs (INPT0-3):
// 'charge_lines' is how many scanlines after VBLANK bit 7 (dump) clears the
// input takes to read 1; negative means nothing is connected (reads 0).
// Charge times are set to 0 on reset (reads 1 once the dump releases).
void tia_set_fire(tia_t* tia, int player, bool pressed);
void tia_set_pot(tia_t* tia, int pot, int charge_lines);

// Audio. Samples (16-bit, 0 to 30720) are queued as the chip runs; take them
// with tia_take_samples, e.g. once a frame. Returns the count taken.
int tia_take_samples(tia_t* tia, int16_t* buffer, int max_samples);
int tia_samples_queued(const tia_t* tia);

// Mute audio channels (bit 0 = channel 0, bit 1 = channel 1)
void tia_set_audio_mute(tia_t* tia, uint8_t mask);

// Set a channel's output level directly, overriding its AUDC/AUDF/AUDV, in
// 1/TIA_FINE_STEP volume steps (0 to 15 * TIA_FINE_STEP); level < 0 hands it
// back to the chip. For sound made off the chip that the TIA would otherwise
// play coarsely, like the DPC's music. Like the mutes, it's the host's: reset
// and state loads leave it alone.
#define TIA_FINE_STEP 256
void tia_set_audio_level(tia_t* tia, int channel, int level);

// Current audio register values, for display: AUDC, AUDF and AUDV
void tia_audio_regs(const tia_t* tia, int channel, uint8_t* audc, uint8_t* audf,
                    uint8_t* audv);

// The channels are clocked clock_hz / TIA_AUDIO_CLOCK_DIVIDER times a second
// (twice a line, ~31.4 kHz)
#define TIA_AUDIO_CLOCK_DIVIDER 114

// Scope: each channel's output (0 or its AUDV, 0-15) at each of the last
// TIA_SCOPE_LEN audio clocks, muted or not. Copies the latest count values
// (at most TIA_SCOPE_LEN), oldest first; returns the count copied. The trace
// is the host's, like the sample queue: reset and state loads don't touch it.
#define TIA_SCOPE_LEN 1024
int tia_audio_scope(const tia_t* tia, int channel, uint8_t* trace, int count);

// How many audio clocks the waveform for AUDC/AUDF takes to repeat, or 0 if
// it doesn't oscillate (AUDC 0 and 11 hold the output). Its frequency is
// clock_hz / TIA_AUDIO_CLOCK_DIVIDER / period. Pure tones repeat in 2
// divider periods, the divide-by-31 ones in 31, poly4 15, poly5 31, poly9
// 511, and poly4 clocked by div31 or poly5 in 465.
int tia_audio_period(uint8_t audc, uint8_t audf);

// Save states, e.g. for rewind: tia_state_size bytes holding the chip's
// registers, counters, inputs and audio dividers. Loading leaves the host's
// side alone: queued samples, mutes and the sample rate. Save at the end of
// a frame (the frame being drawn keeps its first line, and the rest gets
// drawn again); until the next frame completes after a load,
// tia_framebuffer's contents are undefined.
size_t tia_state_size(void);
void tia_save_state(const tia_t* tia, void* state);
void tia_load_state(tia_t* tia, const void* state);

#ifdef __cplusplus
}
#endif

#endif // TIA_H
