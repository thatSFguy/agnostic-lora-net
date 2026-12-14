// Flash layout with the update loader (nRF52840, 4 kB pages). Shared by the loader, the
// application and the build scripts (scripts/loader_image.py parses these defines).
//
//   0x26000 or 0x27000   loader (the SoftDevice ends here; the stock bootloader starts it)
//   0x29000              slot A: the running application
//   0x89000              slot B: a received image, or the previous one after an install
//   0xE9000              scratch, 3 pages
//   0xEC000              status page (lib/fwswap/fwswap.h)
//   0xED000              settings file system (unchanged), then the bootloader at 0xF4000
#ifndef ALN_LOADER_LAYOUT_H
#define ALN_LOADER_LAYOUT_H

#define ALN_SLOT_A        0x29000
#define ALN_SLOT_PAGES    96            /* 384 kB a slot */
#define ALN_SLOT_B        0x89000
#define ALN_SCRATCH       0xE9000
#define ALN_SCRATCH_PAGES 3
#define ALN_STATUS        0xEC000
#define ALN_LAYOUT_END    0xED000

#endif
