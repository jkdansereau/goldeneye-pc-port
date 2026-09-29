#include <ultra64.h>
#include <bondgame.h>
#include "chrobjdata.h"

//D:8003D410
#include <assets/obseg/chr/chrModelFileHeaders.inc.c>

//struct ChrModelFileRecord c_item_entries[] = {
#include <assets/obseg/chr/chrModelFileRecords.inc.c>
#ifdef PORT
/* Mod-loader M1: see chrobjdata.h. Vanilla = the ROM table, exact size. */
struct ChrModelFileRecord *c_item_entries = c_item_entries_rom;
#endif

//D:8003E464
#include <assets/obseg/chr/chrHeadHats.inc.c>
