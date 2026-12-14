// fwswap.h — power-safe firmware slot swap, shared by the loader and the application.
//
// The stock bootloader starts whatever sits at the application start address. We put a
// small loader there; the real application lives in slot A behind it. A new image is
// received into slot B while the application runs. To install it, the application writes
// a request into the status page and resets; the loader then swaps A and B page by page
// through a scratch page, so the old image ends up in B and can be swapped back.
//
// Every step is logged with one word in the status page AFTER it is complete, and every
// step reads only from a page that the step before left intact, so a power cut at any
// point is resumed by redoing one step. Flash bits only go from 1 to 0 without an erase,
// so a log word torn by a power cut is completed by writing the same value again.
//
// Plain C, no allocation, no library calls: the loader is built without libc.
#ifndef ALN_FWSWAP_H
#define ALN_FWSWAP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FWS_PAGE          4096u
#define FWS_MAX_PAGES     128u            // largest slot the status page can log (512 kB)
#define FWS_ERASED        0xFFFFFFFFu

// Status page, in 32-bit words.
#define FWS_W_MAGIC       0u              // FWS_MAGIC
#define FWS_W_SIZE        1u              // bytes of the new image in slot B
#define FWS_W_CRC         2u              // CRC-32 of those bytes
#define FWS_W_NPAGES      3u              // pages to swap: enough to cover the old and the new image
#define FWS_W_CHECK       4u              // fws_req_check(size, crc, npages)
#define FWS_W_COMMIT      5u              // FWS_COMMIT, written last: the request is complete
// The state words sit BEFORE the logs. The loader appends single words, but the application
// can only rewrite the whole page (erase, then program in address order). Whatever prefix
// of the page a power cut leaves behind must read as a safe state: a log word is only ever
// present together with the TRIAL word in front of it.
#define FWS_W_TRIAL       6u              // new image is in slot A
#define FWS_W_CONFIRM     7u              // written by the new image when it is healthy
#define FWS_W_ATTEMPT     8u              // one word for each trial boot
#define FWS_MAX_ATTEMPTS  3u
#define FWS_W_LOG1        16u             // install log, 3 words a page
#define FWS_W_LOG2        (FWS_W_LOG1 + 3u * FWS_MAX_PAGES)   // 400: roll-back log
#define FWS_W_ROLLED      (FWS_W_LOG2 + 3u * FWS_MAX_PAGES)   // 784: old image is back in slot A
#define FWS_W_ABORT       (FWS_W_ROLLED + 1u)                 // slot B failed its CRC; nothing was changed
#define FWS_WORDS         (FWS_PAGE / 4u)

#define FWS_MAGIC         0x554E4C41u     // "ALNU"
#define FWS_COMMIT        0x434F4D54u
#define FWS_MARK          0x4D41524Bu     // value of the TRIAL, ATTEMPT, CONFIRM, ROLLED and ABORT words

typedef struct {
    uint32_t slot_a;        // address of the running image
    uint32_t slot_b;        // address of the staged image
    uint32_t slot_pages;    // size of each slot in pages
    uint32_t scratch;       // address of the scratch pages
    uint32_t scratch_pages; // how many (used in rotation to spread the erases)
    uint32_t status;        // address of the status page
    // Flash access. write() takes whole words at a word-aligned address.
    void (*read)(uint32_t addr, void* dst, uint32_t n);
    void (*write)(uint32_t addr, const void* src, uint32_t n);
    void (*erase)(uint32_t page_addr);
    void (*feed)(void);     // watchdog; may be null
    uint8_t* page;          // FWS_PAGE bytes of working memory
} fws_ctx;

typedef enum {
    FWS_NONE = 0,       // no request: start slot A
    FWS_INSTALLED,      // swap finished on this boot: start slot A (first trial boot)
    FWS_TRIAL,          // a further trial boot: start slot A
    FWS_CONFIRMED,      // the new image confirmed itself: start slot A
    FWS_ROLLED_BACK,    // the old image is back in slot A: start slot A
    FWS_ABORTED         // slot B was bad, nothing was changed: start slot A
} fws_result;

static inline uint32_t fws_req_check(uint32_t size, uint32_t crc, uint32_t npages) {
    return (size * 2654435761u) ^ crc ^ (npages << 20) ^ 0x5AA5C33Cu;
}

// Expected log word for step k of a pass (k = page * 3 + step). Never equal to FWS_ERASED.
static inline uint32_t fws_log_word(uint32_t pass, uint32_t k) {
    return 0xA5000000u | (pass << 20) | (k & 0xFFFFFu);
}

static inline uint32_t fws_crc32_update(uint32_t crc, const uint8_t* p, uint32_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static inline uint32_t fws_word(const fws_ctx* c, uint32_t w) {
    uint32_t v; c->read(c->status + 4u * w, &v, 4); return v;
}
static inline void fws_set_word(const fws_ctx* c, uint32_t w, uint32_t v) {
    c->write(c->status + 4u * w, &v, 4);
}

static inline uint32_t fws_crc_region(const fws_ctx* c, uint32_t addr, uint32_t size) {
    uint32_t crc = 0;
    while (size) {
        uint32_t n = size > FWS_PAGE ? FWS_PAGE : size;
        c->read(addr, c->page, n);
        crc = fws_crc32_update(crc, c->page, n);
        addr += n; size -= n;
        if (c->feed) c->feed();
    }
    return crc;
}

static inline void fws_copy_page(const fws_ctx* c, uint32_t dst, uint32_t src) {
    c->erase(dst);
    c->read(src, c->page, FWS_PAGE);
    c->write(dst, c->page, FWS_PAGE);
    if (c->feed) c->feed();
}

// Swap slot A and slot B over npages, resuming from the log at word `log`. The same
// routine installs (pass 1) and rolls back (pass 2).
static inline void fws_swap(const fws_ctx* c, uint32_t pass, uint32_t log, uint32_t npages) {
    uint32_t k = 0, total = npages * 3u;
    while (k < total && fws_word(c, log + k) == fws_log_word(pass, k)) k++;   // steps already done
    for (; k < total; k++) {
        uint32_t page = k / 3u, off = page * FWS_PAGE;
        uint32_t scr = c->scratch + (page % c->scratch_pages) * FWS_PAGE;
        switch (k % 3u) {
            case 0:  fws_copy_page(c, scr, c->slot_a + off);            break;  // A -> scratch
            case 1:  fws_copy_page(c, c->slot_a + off, c->slot_b + off); break;  // B -> A
            default: fws_copy_page(c, c->slot_b + off, scr);            break;  // scratch -> B
        }
        fws_set_word(c, log + k, fws_log_word(pass, k));
    }
}

// True when the status page holds a complete, self-consistent request.
static inline int fws_request_valid(const fws_ctx* c, uint32_t* size, uint32_t* crc, uint32_t* npages) {
    if (fws_word(c, FWS_W_MAGIC) != FWS_MAGIC || fws_word(c, FWS_W_COMMIT) != FWS_COMMIT) return 0;
    *size = fws_word(c, FWS_W_SIZE); *crc = fws_word(c, FWS_W_CRC); *npages = fws_word(c, FWS_W_NPAGES);
    if (fws_word(c, FWS_W_CHECK) != fws_req_check(*size, *crc, *npages)) return 0;
    if (*npages == 0 || *npages > c->slot_pages || *npages > FWS_MAX_PAGES) return 0;
    if (*size == 0 || *size > *npages * FWS_PAGE) return 0;
    return 1;
}

// Fill the header words of a request into a blank page image (the application writes it).
static inline void fws_make_request(uint32_t* page_words, uint32_t size, uint32_t crc, uint32_t npages) {
    page_words[FWS_W_MAGIC] = FWS_MAGIC;  page_words[FWS_W_SIZE] = size;
    page_words[FWS_W_CRC] = crc;          page_words[FWS_W_NPAGES] = npages;
    page_words[FWS_W_CHECK] = fws_req_check(size, crc, npages);
    page_words[FWS_W_COMMIT] = FWS_COMMIT;
}

// The loader calls this once at every boot, before starting slot A.
static inline fws_result fws_boot(const fws_ctx* c) {
    uint32_t size, crc, npages;
    if (!fws_request_valid(c, &size, &crc, &npages)) return FWS_NONE;
    if (fws_word(c, FWS_W_ABORT) == FWS_MARK) return FWS_ABORTED;
    if (fws_word(c, FWS_W_ROLLED) == FWS_MARK) return FWS_ROLLED_BACK;

    int rolling = fws_word(c, FWS_W_LOG2) != FWS_ERASED;      // a roll-back has started
    if (!rolling && fws_word(c, FWS_W_TRIAL) != FWS_MARK) {
        // Install not finished. Before the first step, slot B must hold what was requested.
        if (fws_word(c, FWS_W_LOG1) == FWS_ERASED && fws_crc_region(c, c->slot_b, size) != crc) {
            fws_set_word(c, FWS_W_ABORT, FWS_MARK);
            return FWS_ABORTED;
        }
        fws_swap(c, 1, FWS_W_LOG1, npages);
        if (fws_crc_region(c, c->slot_a, size) == crc) {       // the copy in slot A is good
            fws_set_word(c, FWS_W_TRIAL, FWS_MARK);
            fws_set_word(c, FWS_W_ATTEMPT, FWS_MARK);
            return FWS_INSTALLED;
        }
        rolling = 1;                                           // flash fault: put the old image back
    }
    if (!rolling) {
        if (fws_word(c, FWS_W_CONFIRM) == FWS_MARK) return FWS_CONFIRMED;
        for (uint32_t i = 0; i < FWS_MAX_ATTEMPTS; i++) {
            if (fws_word(c, FWS_W_ATTEMPT + i) != FWS_MARK) {
                fws_set_word(c, FWS_W_ATTEMPT + i, FWS_MARK);
                return FWS_TRIAL;
            }
        }
        // The new image started FWS_MAX_ATTEMPTS times and never confirmed: roll back.
    }
    fws_swap(c, 2, FWS_W_LOG2, npages);
    fws_set_word(c, FWS_W_ROLLED, FWS_MARK);
    return FWS_ROLLED_BACK;
}

#ifdef __cplusplus
}
#endif
#endif
