/* AssetLibrary_NearestColour(), the firmware's own, for colours.py: reads "colour count p0 p1 ..." lines, prints the index. */
#include "asset_library.c"
#include <stdio.h>
int main(void)
{
    uint32_t Colour, Count, Palette[256];
    while(scanf("%u %u", &Colour, &Count) == 2)
    {
        for(uint32_t Index = 0U; Index < Count; Index++) if(scanf("%u", &Palette[Index]) != 1) return 2;
        printf("%u\n", AssetLibrary_NearestColour(Colour, Palette, Count));
    }
    return 0;
}
