// TIA palettes, generated from each TV standard's hue and luminance steps.
//
// A TIA color byte is HHHHLLL0: a hue (0-15) and a luminance (0-7). Hue 0 is
// grey. On NTSC, hues 1-15 step about 25.7 degrees around the color wheel
// from gold (hue 1) through red, purple, blue and green back to an orange
// close to hue 1. PAL steps hues 2-13 in two interleaved directions from
// gold, and hues 0, 1, 14 and 15 are grey. SECAM has eight fixed colors, one
// per luminance, whatever the hue.

#include "tia.h"

#include <math.h>
#include <stdbool.h>

// Grey level for each luminance, and the brightness of colored hues
static const double grey_level[8]  = { 0.00, 0.25, 0.42, 0.56, 0.69, 0.78, 0.86, 0.93 };
static const double color_level[8] = { 0.17, 0.32, 0.45, 0.57, 0.67, 0.76, 0.84, 0.91 };

#define SATURATION  0.15
#define PI          3.14159265358979323846

static uint8_t clamp_byte(double v) {
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    return (uint8_t)(v * 255.0 + 0.5);
}

// Y plus a chroma vector at 'degrees' in the U/V plane
static uint32_t yuv_color(double y, double degrees, double saturation) {
    double a = degrees * PI / 180.0;
    double u = saturation * cos(a);
    double v = saturation * sin(a);
    double r = y + 1.140 * v;
    double g = y - 0.395 * u - 0.581 * v;
    double b = y + 2.032 * u;
    return 0xFF000000u | ((uint32_t)clamp_byte(r) << 16) |
           ((uint32_t)clamp_byte(g) << 8) | clamp_byte(b);
}

static uint32_t grey(int luma) {
    uint8_t g = clamp_byte(grey_level[luma]);
    return 0xFF000000u | ((uint32_t)g << 16) | ((uint32_t)g << 8) | g;
}

// U/V angle of NTSC hue 1 (gold); later hues step clockwise
#define NTSC_HUE1_ANGLE 167.0
#define NTSC_HUE_STEP   25.7

// PAL: even hues 2-12 step clockwise from gold, odd hues 3-13 the other way
#define PAL_STEP        30.0

static void build_ntsc(uint32_t* pal) {
    for (int c = 0; c < 128; c++) {
        int hue = c >> 3, luma = c & 7;
        pal[c] = hue == 0 ? grey(luma)
                          : yuv_color(color_level[luma], NTSC_HUE1_ANGLE - (hue - 1) * NTSC_HUE_STEP,
                                      SATURATION);
    }
}

static void build_pal(uint32_t* pal) {
    for (int c = 0; c < 128; c++) {
        int hue = c >> 3, luma = c & 7;
        if (hue < 2 || hue > 13) {
            pal[c] = grey(luma);
            continue;
        }
        double angle = (hue & 1) ? NTSC_HUE1_ANGLE + (hue - 1) / 2 * PAL_STEP
                                 : NTSC_HUE1_ANGLE - (hue - 2) / 2 * PAL_STEP;
        pal[c] = yuv_color(color_level[luma], angle, SATURATION);
    }
}

static void build_secam(uint32_t* pal) {
    // Black, blue, red, magenta, green, cyan, yellow, white
    static const uint32_t secam[8] = {
        0xFF000000, 0xFF2121FF, 0xFFF03C79, 0xFFFF50FF,
        0xFF7FFF00, 0xFF7FFFFF, 0xFFFFFF3F, 0xFFFFFFFF
    };
    for (int c = 0; c < 128; c++) {
        pal[c] = secam[c & 7];
    }
}

const uint32_t* tia_palette(tia_standard_t standard) {
    static uint32_t palettes[3][256];
    static bool built;
    if (!built) {
        uint32_t base[3][128];
        build_ntsc(base[TIA_NTSC]);
        build_pal(base[TIA_PAL]);
        build_secam(base[TIA_SECAM]);
        for (int s = 0; s < 3; s++) {
            for (int i = 0; i < 256; i++) {
                palettes[s][i] = base[s][i >> 1];
            }
        }
        built = true;
    }
    if (standard < TIA_NTSC || standard > TIA_SECAM) {
        standard = TIA_NTSC;
    }
    return palettes[standard];
}
