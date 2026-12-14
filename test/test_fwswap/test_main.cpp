// Host tests for lib/fwswap: a simulated NOR flash with a power cut injected at every
// possible write or erase, including cuts that leave a word or a page half done.
#include <unity.h>
#include <string.h>
#include <stdlib.h>
#include <setjmp.h>
#include <vector>
#include "fwswap.h"

namespace {
const uint32_t BASE = 0x29000, SLOT_PAGES = 6, SCRATCH_PAGES = 3;
const uint32_t SLOT_A = BASE, SLOT_B = SLOT_A + SLOT_PAGES * FWS_PAGE;
const uint32_t SCRATCH = SLOT_B + SLOT_PAGES * FWS_PAGE, STATUS = SCRATCH + SCRATCH_PAGES * FWS_PAGE;
const uint32_t END = STATUS + FWS_PAGE;

std::vector<uint8_t> flash;
long    ops_left = -1;      // flash operations until the power cut; -1 = never
bool    torn = false;       // the cut operation is left half done
jmp_buf cut;
uint8_t pagebuf[FWS_PAGE];
unsigned rnd_state = 1;
unsigned rnd() { rnd_state = rnd_state * 1103515245u + 12345u; return (rnd_state >> 16) & 0x7FFF; }

void f_read(uint32_t a, void* d, uint32_t n) { TEST_ASSERT(a >= BASE && a + n <= END); memcpy(d, &flash[a - BASE], n); }
void f_write(uint32_t a, const void* s, uint32_t n) {
    TEST_ASSERT(a >= BASE && a + n <= END && (a & 3) == 0 && (n & 3) == 0);
    const uint8_t* p = (const uint8_t*)s;
    uint32_t done = n;
    if (ops_left == 0) done = torn ? (rnd() % (n + 1)) : 0;
    for (uint32_t i = 0; i < done; i++) flash[a - BASE + i] &= p[i];                  // NOR: bits only clear
    if (ops_left == 0) {
        if (torn && done < n) flash[a - BASE + done] &= (uint8_t)(p[done] | rnd());   // a half-written byte
        longjmp(cut, 1);
    }
    if (ops_left > 0) ops_left--;
}
void f_erase(uint32_t a) {
    TEST_ASSERT(a >= BASE && a + FWS_PAGE <= END && (a % FWS_PAGE) == 0);
    if (ops_left == 0) {
        if (torn) for (uint32_t i = 0; i < FWS_PAGE; i++) flash[a - BASE + i] |= (uint8_t)rnd();  // partly erased
        longjmp(cut, 1);
    }
    memset(&flash[a - BASE], 0xFF, FWS_PAGE);
    if (ops_left > 0) ops_left--;
}
fws_ctx ctx = { SLOT_A, SLOT_B, SLOT_PAGES, SCRATCH, SCRATCH_PAGES, STATUS, f_read, f_write, f_erase, nullptr, pagebuf };

std::vector<uint8_t> image(uint32_t size, uint8_t seed) {
    std::vector<uint8_t> v(size);
    for (uint32_t i = 0; i < size; i++) v[i] = (uint8_t)(seed + i * 7 + (i >> 8));
    return v;
}
void put(uint32_t addr, const std::vector<uint8_t>& v) { memcpy(&flash[addr - BASE], v.data(), v.size()); }
bool holds(uint32_t addr, const std::vector<uint8_t>& v) { return memcmp(&flash[addr - BASE], v.data(), v.size()) == 0; }
void word(uint32_t w, uint32_t v) { uint32_t cur; memcpy(&cur, &flash[STATUS - BASE + 4 * w], 4); cur &= v; memcpy(&flash[STATUS - BASE + 4 * w], &cur, 4); }

std::vector<uint8_t> OLD, NEW;
uint32_t NPAGES;

// Fresh flash: old image in A, new image in B, a committed request.
void stage(uint32_t old_size, uint32_t new_size) {
    flash.assign(END - BASE, 0xFF);
    OLD = image(old_size, 0x11); NEW = image(new_size, 0x77);
    put(SLOT_A, OLD); put(SLOT_B, NEW);
    uint32_t big = old_size > new_size ? old_size : new_size;
    NPAGES = (big + FWS_PAGE - 1) / FWS_PAGE;
    uint32_t crc = fws_crc32_update(0, NEW.data(), (uint32_t)NEW.size());
    word(FWS_W_MAGIC, FWS_MAGIC); word(FWS_W_SIZE, new_size); word(FWS_W_CRC, crc); word(FWS_W_NPAGES, NPAGES);
    word(FWS_W_CHECK, fws_req_check(new_size, crc, NPAGES)); word(FWS_W_COMMIT, FWS_COMMIT);
    ops_left = -1; torn = false;
}
// One boot of the loader with the power cut after `ops` flash operations. Returns false if cut.
bool boot(long ops, bool tear, fws_result* r) {
    ops_left = ops; torn = tear;
    if (setjmp(cut)) { ops_left = -1; return false; }
    *r = fws_boot(&ctx);
    ops_left = -1;
    return true;
}
} // namespace

void setUp() {}
void tearDown() {}

void test_no_request_changes_nothing() {
    flash.assign(END - BASE, 0xFF);
    OLD = image(5000, 1); put(SLOT_A, OLD);
    std::vector<uint8_t> before = flash;
    fws_result r; TEST_ASSERT(boot(-1, false, &r));
    TEST_ASSERT_EQUAL(FWS_NONE, r);
    TEST_ASSERT(before == flash);
}

void test_uncommitted_or_damaged_request_is_ignored() {
    stage(9000, 12000);
    uint32_t zero = 0; memcpy(&flash[STATUS - BASE + 4 * FWS_W_COMMIT], &zero, 4);
    std::vector<uint8_t> before = flash;
    fws_result r; TEST_ASSERT(boot(-1, false, &r));
    TEST_ASSERT_EQUAL(FWS_NONE, r); TEST_ASSERT(before == flash);
    stage(9000, 12000);
    flash[STATUS - BASE + 4 * FWS_W_SIZE] &= 0x0F;                   // header no longer matches its check word
    before = flash;
    TEST_ASSERT(boot(-1, false, &r));
    TEST_ASSERT_EQUAL(FWS_NONE, r); TEST_ASSERT(before == flash);
}

void test_install_then_confirm() {
    stage(9000, 14000);
    fws_result r; TEST_ASSERT(boot(-1, false, &r));
    TEST_ASSERT_EQUAL(FWS_INSTALLED, r);
    TEST_ASSERT(holds(SLOT_A, NEW)); TEST_ASSERT(holds(SLOT_B, OLD));
    word(FWS_W_CONFIRM, FWS_MARK);                                   // the new image is healthy
    for (int i = 0; i < 5; i++) { TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_CONFIRMED, r); }
    TEST_ASSERT(holds(SLOT_A, NEW));
}

void test_unconfirmed_image_is_rolled_back() {
    stage(14000, 9000);                                              // old image larger than new
    fws_result r; TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_INSTALLED, r);
    for (uint32_t i = 1; i < FWS_MAX_ATTEMPTS; i++) { TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_TRIAL, r); }
    TEST_ASSERT(holds(SLOT_A, NEW));
    TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_ROLLED_BACK, r);
    TEST_ASSERT(holds(SLOT_A, OLD)); TEST_ASSERT(holds(SLOT_B, NEW));
    std::vector<uint8_t> before = flash;
    TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_ROLLED_BACK, r);
    TEST_ASSERT(before == flash);                                    // and it stays put
}

void test_bad_staged_image_is_refused() {
    stage(9000, 12000);
    flash[SLOT_B - BASE + 4321] ^= 0x10;
    fws_result r; TEST_ASSERT(boot(-1, false, &r));
    TEST_ASSERT_EQUAL(FWS_ABORTED, r);
    TEST_ASSERT(holds(SLOT_A, OLD));
    TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_ABORTED, r);
}

// Cut the power after every possible number of flash operations, clean and torn, during
// the install and during the roll-back. Whatever happens, repeated boots must end with a
// whole image in slot A: the new one, or the old one after a roll-back.
static void power_cut_sweep(bool tear, bool confirm) {
    for (long cutat = 0; ; cutat++) {
        stage(13000, 17000);
        rnd_state = (unsigned)cutat * 7919u + (tear ? 1 : 0);
        fws_result r = FWS_NONE;
        bool finished = boot(cutat, tear, &r);
        int boots = 1;
        // A second cut a little later, then run to completion.
        if (!finished) { finished = boot(cutat % 5, tear, &r); boots++; }
        while (!finished) { finished = boot(-1, false, &r); boots++; TEST_ASSERT(boots < 10); }
        // Play out the trial: either the image confirms, or it never does.
        int guard = 0;
        while (r == FWS_INSTALLED || r == FWS_TRIAL) {
            if (confirm) word(FWS_W_CONFIRM, FWS_MARK);
            // roll-back sweep: cut inside the roll-back too
            if (!boot(confirm ? -1 : cutat, tear, &r)) { while (!boot(-1, false, &r)) {} }
            TEST_ASSERT(++guard < 20);
        }
        if (r == FWS_CONFIRMED) { TEST_ASSERT(holds(SLOT_A, NEW)); TEST_ASSERT(holds(SLOT_B, OLD)); }
        else if (r == FWS_ROLLED_BACK) { TEST_ASSERT(holds(SLOT_A, OLD)); TEST_ASSERT(holds(SLOT_B, NEW)); }
        else TEST_FAIL_MESSAGE("unexpected final state");
        TEST_ASSERT(!confirm || r == FWS_CONFIRMED || r == FWS_ROLLED_BACK);
        if (boots == 1 && cutat > 400) break;                        // the cut no longer lands inside the work
    }
}
void test_power_cut_clean_confirm()  { power_cut_sweep(false, true); }
void test_power_cut_torn_confirm()   { power_cut_sweep(true,  true); }
void test_power_cut_clean_rollback() { power_cut_sweep(false, false); }
void test_power_cut_torn_rollback()  { power_cut_sweep(true,  false); }

// The application confirms by rewriting the whole status page: erase, then program in
// address order. Cut that rewrite after any number of words: the new image must stay in
// slot A and must never be half swapped.
void test_confirm_by_page_rewrite_is_safe_at_any_cut() {
    for (uint32_t words = 0; words <= FWS_WORDS; words += (words < 24 ? 1 : 37)) {
        stage(13000, 17000);
        fws_result r; TEST_ASSERT(boot(-1, false, &r)); TEST_ASSERT_EQUAL(FWS_INSTALLED, r);
        std::vector<uint8_t> want(flash.begin() + (STATUS - BASE), flash.begin() + (STATUS - BASE) + FWS_PAGE);
        uint32_t mark = FWS_MARK; memcpy(&want[4 * FWS_W_CONFIRM], &mark, 4);
        memset(&flash[STATUS - BASE], 0xFF, FWS_PAGE);                       // erased ...
        memcpy(&flash[STATUS - BASE], want.data(), 4 * words);               // ... and partly programmed
        for (int i = 0; i < 6; i++) {                                        // boots until it settles
            TEST_ASSERT(boot(-1, false, &r));
            TEST_ASSERT(holds(SLOT_A, NEW));
            if (r == FWS_TRIAL) word(FWS_W_CONFIRM, FWS_MARK);               // the healthy image confirms again
        }
        TEST_ASSERT(r == FWS_NONE || r == FWS_ABORTED || r == FWS_CONFIRMED);
    }
}

void test_status_layout_fits() {
    TEST_ASSERT(FWS_W_COMMIT < FWS_W_TRIAL && FWS_W_ATTEMPT + FWS_MAX_ATTEMPTS <= FWS_W_LOG1);
    TEST_ASSERT(FWS_W_TRIAL < FWS_W_LOG1 && FWS_W_CONFIRM < FWS_W_LOG1);
    TEST_ASSERT(FWS_W_ABORT < FWS_WORDS);
    for (uint32_t k = 0; k < 3 * FWS_MAX_PAGES; k++) {
        TEST_ASSERT(fws_log_word(1, k) != FWS_ERASED && fws_log_word(1, k) != fws_log_word(2, k));
    }
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_no_request_changes_nothing);
    RUN_TEST(test_uncommitted_or_damaged_request_is_ignored);
    RUN_TEST(test_install_then_confirm);
    RUN_TEST(test_unconfirmed_image_is_rolled_back);
    RUN_TEST(test_bad_staged_image_is_refused);
    RUN_TEST(test_power_cut_clean_confirm);
    RUN_TEST(test_power_cut_torn_confirm);
    RUN_TEST(test_power_cut_clean_rollback);
    RUN_TEST(test_power_cut_torn_rollback);
    RUN_TEST(test_confirm_by_page_rewrite_is_safe_at_any_cut);
    RUN_TEST(test_status_layout_fits);
    return UNITY_END();
}
