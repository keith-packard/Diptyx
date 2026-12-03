#pragma once
#include <math.h>

// The spacing settings (line and paragraph spacing, paragraph indent, and the margins) are
// fixed point with 8 fraction bits, each in its own unit: lines, ems, or points. Settings
// files store them as decimal numbers of those units, marked with SPACING_UNITS; files
// without the mark hold older units, which are ignored.
static constexpr int SPACING_ONE = 1 << 8;
static constexpr int SPACING_UNITS = 2;

// This returns a spacing setting times an amount of its unit (a line height, an em),
// rounded down.
static inline int spacingOf(int spacing, int amount) { return spacing * amount / SPACING_ONE; }
static inline double spacingToJSON(int spacing) { return (double)spacing / SPACING_ONE; }
static inline int spacingFromJSON(double value) { return (int)lround(value * SPACING_ONE); }
