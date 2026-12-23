/**
 * @file system_font_bold.h
 * @brief SystemFontBold, one of the fonts built into the firmware.
 *
 * Defined in system_font_bold.c, which the build makes with tools/system_fonts.py: only
 * the sizes, and in bold only the characters, the firmware's own screens
 * draw. Games use the System Font asset files instead.
 */

#ifndef SYSTEM_FONT_BOLD_H
#define SYSTEM_FONT_BOLD_H

#include "font.h"

extern const Font SystemFontBold20;
extern const Font SystemFontBold28;
extern const Font SystemFontBold36;

#endif /* SYSTEM_FONT_BOLD_H */
