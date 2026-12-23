#ifndef FSCK_H
#define FSCK_H
#include <stdint.h>
/* Independent check of the RAM disk's FAT12/16. Returns 0 when consistent;
   Lost receives clusters in use that nothing reaches, Long chains longer than their file. */
extern int FsckFatCopiesDiffer;
int Fsck(uint32_t *Lost, uint32_t *Long, char *Problem);
/* Read a file by path ("ASSETS/X.DSA" or "X.DSG"); returns size or -1. */
long FsckRead(const char *Path, uint8_t *Out, long Capacity);
#endif
