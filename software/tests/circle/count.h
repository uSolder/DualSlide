/* Forced into render.c by the circle suite (-include): counts its memset calls. */
#include <string.h>
void *CountMemset(void *Destination, int Value, size_t Size);
#define memset CountMemset
