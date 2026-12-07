# tia — Atari TIA emulation

A C library that emulates the Atari 2600's TIA (Television Interface Adaptor): its video, sound and input ports. It's written in C99 with no dependencies beyond the C standard library and libm, and its header is usable from C++.

It was written for an Atari 2600 emulator.

## Features

- **Clocked one color clock at a time.** Register writes land at the exact pixel they happen on, so mid-line tricks (asymmetric playfields, multi-sprite kernels, 48-pixel displays) work.
- **Objects:** two players (all NUSIZ copy and size modes, reflection, vertical delay), two missiles (sizes, copies, RESMP locking to the player), the ball (sizes, vertical delay) and the 40-bit playfield (reflection, score mode, priority).
- **Position counters as on the chip.** Each object has a 160-step counter clocked by motion clocks, and drawing starts a fixed delay after the counter decodes a copy's start. This gives the hardware's behavior without special cases:
  - RESPx in the visible area puts a player 5 pixels after the reset and a missile or ball 4 after. A reset during HBLANK puts players at pixel 3 and missiles and the ball at 2.
  - The main copy isn't drawn on the line of its RESP, but the extra copies are. The ball is drawn on its RESBL line.
  - Double and quad width players start a pixel later.
  - Objects keep drawing a copy that started before a reset.
- **HMOVE:** motion clocks are delivered every 4 color clocks during HBLANK, by the 4-bit comparator scheme. HMOVE right after WSYNC moves objects by HMxx (−8 to +7) and blanks the line's first 8 pixels (the HMOVE bar). HMOVE at cycle 73–74 moves them on the next line with no bar and 8 pixels further left. HMOVE later in the line only partly moves objects, as on hardware.
- **Collisions:** all 15 latches, in the 8 read registers, cleared by CXCLR. They register during VBLANK too.
- **Inputs:** fire buttons (INPT4/5) with the VBLANK latch mode, and paddle pots (INPT0–3) with dumping by VBLANK bit 7 and a charge time in scanlines.
- **Sound:** both channels, all 16 AUDC distortions. The divide-by-N counter, the divide-by-31 and the 4-, 5- and 9-bit polys are modeled on the chip's, the polys as their shift registers. The channels are clocked twice per scanline (~31.4 kHz) and box-filtered to any output rate.
- **Palettes:** NTSC, PAL and SECAM palettes, generated from each standard's hue steps.
- **Save states:** `tia_save_state` / `tia_load_state` (`tia_state_size` bytes, 456 on 64-bit) for rewind. They hold the chip's registers, counters, inputs and audio dividers. The host's side (queued samples, the scope trace, mutes, sample rate) is left alone on load.

### Not emulated

- The "HMOVE in the visible area" extra-clock effects (Stella's "inverted phase" clocks). Late HMOVEs give only the clocks that fall in HBLANK.
- Playfield and graphics write delays shorter than a CPU cycle. Writes take effect at the color clock they're made on; the playfield is sampled every 4 pixels.
- RSYNC beyond restarting the line, and the TIA's undocumented NUSIZ-change-during-draw glitches.
- Nonlinear audio mixing: channels are summed linearly.

## Timing conventions

A write takes effect at the color clock the host makes it on, and the visible line starts at color clock 68. If the host makes a CPU write at the end of the instruction (color clock 3C for an instruction ending on cycle C of the line), that gives the familiar RESP0 position of 3C − 68 + 5.

Frames end when VSYNC turns off: the next line is line 0 of the next frame. A game that never turns VSYNC off gets a frame every 400 lines.

## Output

- **Video:** a framebuffer of TIA color values (one byte per pixel, 160 per line, up to 320 lines), double buffered. `tia_framebuffer` returns the last completed frame. Blanked pixels (VBLANK, VSYNC, HBLANK, the HMOVE bar) are 0. Map them through `tia_palette`.
- **Audio:** 16-bit samples, 0 to 30,720: 1,024 per volume step per channel. They are queued (16,384 samples) for `tia_take_samples`.
- **For display:** `tia_audio_regs` gives a channel's AUDC/AUDF/AUDV. `tia_audio_scope` gives its output (0 or AUDV) at each of the last 1,024 audio clocks, muted or not. `tia_audio_period` gives how many audio clocks an AUDC/AUDF waveform takes to repeat, so its pitch is clock_hz / 114 / period.

## Building

```sh
make            # build/libtia.a and tia_video_test
make test       # build and run tia_video_test
make clean
```

It needs only a C99 compiler and libm. To use the library in a program, add `src/` to its include path and link `build/libtia.a` and libm, or compile `src/tia.c` and `src/tia_palette.c` along with the program.

## Usage

```c
tia_t* tia = tia_create(TIA_CLOCK_NTSC, 44100);

// For each CPU instruction: run the TIA to the access, then read or write
tia_run(tia, 3 * cycles_so_far_in_instruction);
tia_write(tia, TIA_COLUBK, 0x84);

// After a write to WSYNC, hold the CPU until the line ends
if (tia_take_wsync(tia)) {
    tia_run(tia, tia_clocks_to_line_end(tia));
}

// Each frame
if (tia_frame_count(tia) != last) {
    const uint8_t* pixels = tia_framebuffer(tia);
    const uint32_t* palette = tia_palette(TIA_NTSC);
    int16_t samples[2048];
    int n = tia_take_samples(tia, samples, 2048);
}
```

Reads return bits 7 and 6. On the 2600 the other bits are left from the data bus, so the host ORs them in.

Save states are meant to be taken between frames, right after `tia_frame_count` changes. The state keeps the first line of the frame being drawn, which may already have a few clocks drawn; the rest of that frame is drawn again after a load. `tia_framebuffer` is undefined after a load until the next frame completes, so rewind should keep its own copy of each frame's pixels.

## Tests

`tia_video_test` drives the chip with writes at chosen CPU cycles and checks object positions (HBLANK and visible resets, copies, wide players), HMOVE (amounts, the bar, cycle 74), the playfield (halves, reflection, score mode, priority), VDEL and collisions.

## License

MIT; see [LICENSE](LICENSE).
