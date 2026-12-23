/* Asset memory, as the linker script gives it. (mingw32 adds a leading underscore.) */
#ifndef ASSET_MEMORY
#define ASSET_MEMORY 121152
#endif
#define S(x) #x
#define SPACE(x) S(x)
__asm__(".data\n.balign 32\n.globl ___asset_memory_start__\n___asset_memory_start__:\n.space " SPACE(ASSET_MEMORY) "\n.globl ___asset_memory_end__\n___asset_memory_end__:\n");
