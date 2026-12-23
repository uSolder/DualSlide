/**
 * @file system_font.h
 * @brief SystemFont, one of the fonts built into the firmware.
 *
 * Defined in system_font.c, which the build makes with tools/system_fonts.py: only
 * the sizes, and in bold only the characters, the firmware's own screens
 * draw. Games use the System Font asset files instead.
 */

#ifndef SYSTEM_FONT_H
#define SYSTEM_FONT_H

#include "font.h"

extern const Font SystemFont20;
extern const Font SystemFont36;

#endif /* SYSTEM_FONT_H */
