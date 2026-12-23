#include "fsck.h"
#include "ramdisk.h"
#include <stdio.h>
#include <string.h>

static uint32_t Spc, Reserved, Fats, RootEntries, Spf, RootSector, DataSector, Clusters, Fat16;
static uint8_t Used[65536];
int FsckFatCopiesDiffer;

static uint16_t R16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t R32(const uint8_t *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void Geometry(void)
{
    const uint8_t *b = RamDisk[0];
    uint32_t total;
    Spc = b[13]; Reserved = R16(&b[14]); Fats = b[16]; RootEntries = R16(&b[17]); Spf = R16(&b[22]);
    total = R16(&b[19]) ? R16(&b[19]) : R32(&b[32]);
    RootSector = Reserved + Fats * Spf;
    DataSector = RootSector + (RootEntries * 32 + 511) / 512;
    Clusters = (total - DataSector) / Spc;
    Fat16 = Clusters > 4084;
}

static uint32_t Next(uint32_t c)
{
    const uint8_t *fat = RamDisk[Reserved];
    if(Fat16) return R16(&fat[c * 2]);
    uint32_t v = R16(&fat[c + c / 2]);
    return (c & 1) ? v >> 4 : v & 0xFFF;
}
static int Eoc(uint32_t v) { return v >= (Fat16 ? 0xFFF8u : 0xFF8u); }
static int Data(uint32_t c) { return c >= 2 && c < 2 + Clusters; }

static uint8_t *EntryAt(uint32_t dirCluster, uint32_t index)
{
    if(dirCluster == 0) { if(index >= RootEntries) return NULL; return &RamDisk[RootSector + index / 16][(index % 16) * 32]; }
    uint32_t per = Spc * 16, c = dirCluster;
    for(uint32_t k = 0; k < index / per; k++) { c = Next(c); if(!Data(c)) return NULL; }
    return &RamDisk[DataSector + (c - 2) * Spc + (index % per) / 16][(index % 16) * 32];
}

static int Walk(uint32_t dirCluster, int depth, uint32_t *Long, char *Problem)
{
    if(depth > 8) { strcpy(Problem, "too deep"); return 1; }
    if(dirCluster)
    {
        for(uint32_t c = dirCluster, n = 0;; n++)
        {
            if(!Data(c) || Used[c]) { strcpy(Problem, "bad folder chain"); return 1; }
            Used[c] = 1;
            uint32_t x = Next(c);
            if(Eoc(x)) break;
            c = x;
        }
    }
    for(uint32_t i = 0;; i++)
    {
        uint8_t *e = EntryAt(dirCluster, i);
        if(!e || e[0] == 0) break;
        if(e[0] == 0xE5 || e[11] == 0x0F || (e[11] & 8) || e[0] == '.') continue;
        uint32_t first = R16(&e[26]), size = R32(&e[28]);
        if(e[11] & 0x10) { if(Walk(first, depth + 1, Long, Problem)) return 1; continue; }
        uint32_t need = (size + Spc * 512 - 1) / (Spc * 512), n = 0;
        if(!need) { if(first) { strcpy(Problem, "empty file with clusters"); return 1; } continue; }
        /* A file is its first `need` clusters; a chain running on past them is only wasteful. */
        for(uint32_t c = first;; )
        {
            if(!Data(c) || Used[c]) { sprintf(Problem, "bad or shared chain in %.11s", (char *)e); return 1; }
            Used[c] = 1; n++;
            uint32_t x = Next(c);
            if(Eoc(x)) break;
            if(n == need) { (*Long)++; break; }
            c = x;
        }
        if(n < need) { sprintf(Problem, "chain too short in %.11s", (char *)e); return 1; }
    }
    return 0;
}

int Fsck(uint32_t *Lost, uint32_t *Long, char *Problem)
{
    Geometry();
    memset(Used, 0, sizeof(Used));
    *Lost = 0; *Long = 0; Problem[0] = 0;
    /* Every FAT copy matches the first. */
    FsckFatCopiesDiffer = 0;
    for(uint32_t f = 1; f < Fats; f++)
        if(memcmp(RamDisk[Reserved], RamDisk[Reserved + f * Spf], Spf * 512)) FsckFatCopiesDiffer = 1;
    if(Walk(0, 0, Long, Problem)) return 1;
    for(uint32_t c = 2; c < 2 + Clusters; c++) if(Next(c) != 0 && !Used[c]) (*Lost)++;
    return 0;
}

static uint8_t *Lookup(uint32_t dir, const char *part, int len)
{
    char want[11];
    const char *dot = memchr(part, '.', len);
    int base = dot ? (int)(dot - part) : len;
    memset(want, ' ', 11);
    memcpy(want, part, base);
    if(dot) memcpy(want + 8, dot + 1, len - base - 1);
    for(uint32_t i = 0;; i++)
    {
        uint8_t *e = EntryAt(dir, i);
        if(!e || !e[0]) return NULL;
        if(e[0] != 0xE5 && e[11] != 0x0F && !memcmp(e, want, 11)) return e;
    }
}

long FsckRead(const char *Path, uint8_t *Out, long Capacity)
{
    const char *slash = strchr(Path, '/');
    uint32_t dir = 0;
    uint8_t *e;
    Geometry();
    if(slash)
    {
        e = Lookup(0, Path, (int)(slash - Path));
        if(!e || !(e[11] & 0x10)) return -1;
        dir = R16(&e[26]);
        Path = slash + 1;
    }
    e = Lookup(dir, Path, (int)strlen(Path));
    if(!e || (e[11] & 0x10)) return -1;
    uint32_t size = R32(&e[28]), c = R16(&e[26]);
    if((long)size > Capacity) return -1;
    for(uint32_t done = 0; done < size; )
    {
        uint32_t n = size - done > Spc * 512 ? Spc * 512 : size - done;
        memcpy(Out + done, RamDisk[DataSector + (c - 2) * Spc], n);
        done += n; c = Next(c);
    }
    return (long)size;
}
