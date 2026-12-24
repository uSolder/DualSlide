/* The firmware's asset memory need (reported when it refuses a game as too large) against dsformat.asset_memory().
 * argv: NEED, then S:NAME:IDENT:KIND (S sample, F font, I sprite, D data) for each shared asset in DEPS order and P:NAME for each private one. */
#include "asset_library.h"
#include "fat_format.h"
#include "ramdisk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static bool Source(void *C, uint32_t O, void *D, uint32_t S) { memcpy(D, (uint8_t *)C + O, S); return true; }
static uint32_t ReadFix(const char *Name, uint8_t *Buf, uint32_t Max)
{
    char Path[64]; FILE *f; uint32_t n;
    snprintf(Path, sizeof(Path), "rule/%s.DSA", Name); f = fopen(Path, "rb"); if(!f) exit(3);
    n = (uint32_t)fread(Buf, 1, Max, f); fclose(f); return n;
}
int main(int argc, char **argv)
{
    uint32_t Want = (uint32_t)atoi(argv[1]);
    FAT_DirectoryTypeDef d; char s[11];
    static uint8_t Buf[200000], Chunk[600000];
    GameFile_DependencyTypeDef Deps[16]; uint32_t n = 0;
    GameFile_FileEntryTypeDef Entries[64]; uint32_t p = 0;
    char Names[64][16];
    if(!FATFormat_Format("DUALSLIDE", 1) || !FAT_Mount()) return 2;
    memcpy(s, "ASSETS     ", 11); if(!FAT_CreateDirectory(s, &d)) return 2;
    memset(Deps, 0, sizeof(Deps));
    for(int i = 2; i < argc; i++)
    {
        if(argv[i][0] == 'S')
        {
            char Name[16], Id[64], Kind = 'S'; FAT_FileTypeDef File; uint32_t Size;
            sscanf(argv[i], "S:%15[^:]:%63[^:]:%c", Name, Id, &Kind);
            Size = ReadFix(Name, Buf, sizeof(Buf));
            memset(s, ' ', 11); memcpy(s, Name, strlen(Name)); memcpy(s + 8, "DSA", 3);
            if(!FAT_CreateFileFrom(&d, s, 0x20, Size, Source, Buf, &File, NULL)) return 2;
            strcpy(Deps[n].Identifier, Id); Deps[n].Type = (Kind == 'F') ? ASSET_FILE_TYPE_FONT : (Kind == 'I') ? ASSET_FILE_TYPE_SPRITE : (Kind == 'D') ? ASSET_FILE_TYPE_DATA : ASSET_FILE_TYPE_SAMPLE; Deps[n].MinimumVersion.Major = 1; strcpy(Deps[n].Name, "x"); n++;
        }
        else strcpy(Names[p++], argv[i] + 2);
    }
    /* The private assets as an ASET chunk, alone in a file. */
    AssetLibrary_PrivateTypeDef Private; FAT_FileTypeDef Game;
    uint32_t At = (uint32_t)(sizeof(GameFile_AssetsTypeDef) + p * sizeof(GameFile_FileEntryTypeDef));
    memset(Chunk, 0, sizeof(Chunk));
    for(uint32_t k = 0; k < p; k++)
    {
        At = (At + 15U) & ~15U;
        Entries[k].Offset = At; Entries[k].Size = ReadFix(Names[k], Chunk + At, sizeof(Chunk) - At);
        At += Entries[k].Size;
    }
    if(p)
    {
        memcpy(s, "GAME    BIN", 11);
        static const FAT_DirectoryTypeDef Root = { 0 };
        if(!FAT_CreateFileFrom(&Root, s, 0x20, At, Source, Chunk, &Game, NULL)) return 2;
        Private.File = &Game; Private.ChunkOffset = 0; Private.ChunkSize = At; Private.Entries = Entries; Private.Count = p;
    }
    AssetLibrary_Scan();
    AssetLibrary_ProblemTypeDef P;
    bool Ok = AssetLibrary_Check(Deps, n, p ? &Private : NULL, &P);
    /* Asset memory is ASSET_MEMORY bytes here: anything that needs more is refused with what it needs. */
    if(Want <= ASSET_MEMORY)
    {
        printf("firmware %s, dsformat %u B", Ok ? "fits it" : "refuses it", Want);
        return !Ok;
    }
    printf("firmware needs %u B, dsformat %u B%s", Ok ? 0 : P.MemoryNeeded, Want, Ok ? " -- unexpectedly fits" : "");
    if(!Ok && P.Result != ASSET_LIBRARY_TOO_LARGE) printf(" -- refused for another reason (%d)", P.Result);
    return Ok || P.Result != ASSET_LIBRARY_TOO_LARGE || P.MemoryNeeded != Want;
}
