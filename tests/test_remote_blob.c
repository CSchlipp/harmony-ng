/* The remote's blob receiver (remote_blob.c): chunks of both sizes in any order, repeated and lost, a
 * transfer cut in the middle and resumed, and chunks of the other size after a resume give the file sent. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "remote_blob.h"
#include "remote_state.h"
#include "sha256.h"

#define SIZE 300001u
static uint8_t s_data[SIZE], s_file[SIZE];
static rf_frame_t s_ack;
static int s_installed;
static uint64_t s_now = 1000;

volatile bool g_running = true, g_is_ota_updating;
uint8_t g_remote_slot = 1, g_tx_seq;
int g_rf_fd = -1;
time_t g_last_activity_time;
uint64_t get_monotonic_ms(void) { return s_now; }
void remote_rf_set_power_mode(uint8_t mode) { (void)mode; }
int rf_send_frame(rf_frame_t *f) { s_ack = *f; return 0; }

static uint8_t accept_any(uint8_t fmt, uint32_t size, uint32_t crc) { (void)fmt; (void)size; (void)crc; return RF_BLOB_OK; }
static uint8_t install(const char *path, uint8_t *detail) {
    (void)detail;
    FILE *f = fopen(path, "rb");
    assert(f && fread(s_file, 1, SIZE, f) == SIZE && fgetc(f) == EOF);
    fclose(f);
    s_installed++;
    return RF_BLOB_OK;
}

static void start(void) {
    uint8_t p[10] = { 0x77, RF_BLOB_FMT_RAW };
    uint32_t size = SIZE, crc = rf_crc32(s_data, SIZE);
    memcpy(&p[2], &size, 4);
    memcpy(&p[6], &crc, 4);
    rf_frame_t f;
    rf_build_frame(&f, 1, RF_MSG_BLOB_START, 1, RF_FLAG_ACK_REQ, p, sizeof(p));
    assert(remote_blob_handle_frame(&f) && s_ack.payload[1] == RF_BLOB_OK && s_ack.payload[9] == RF_LARGE_DATA_BYTES);
}

/* go-back-N over a window sent in a shuffled order, a tenth of it lost; stops after stop chunks */
static uint32_t transfer(uint32_t from, uint32_t bytes, uint32_t stop) {
    uint32_t tot = (SIZE + bytes - 1) / bytes;
    while (from < tot && from < stop) {
        uint32_t n = tot - from < 600 ? tot - from : 600, order[600];
        for (uint32_t i = 0; i < n; i++) order[i] = from + i;
        for (uint32_t i = n; i > 1; i--) {
            uint32_t j = (uint32_t)rand() % i, t = order[i - 1];
            order[i - 1] = order[j];
            order[j] = t;
        }
        uint8_t d[2 + RF_LARGE_DATA_BYTES];
        for (uint32_t i = 0; i < n; i++) {
            uint32_t idx = order[i], off = idx * bytes;
            if (rand() % 10 == 0 && i + 1 < n) continue;
            d[0] = (uint8_t)(RF_OTA_HDR_DATA | (idx & 0x0F) | (i + 1 == n ? RF_OTA_HDR_ACK : 0));
            d[1] = (uint8_t)(idx >> 4);
            memcpy(&d[2], &s_data[off], SIZE - off < bytes ? SIZE - off : bytes);
            assert(remote_blob_data(d, (uint16_t)bytes));
        }
        from = rf_get_contig(s_ack.payload);
    }
    return from;
}

static void end(void) {
    uint8_t p[21] = { 1 };
    sha256_ctx_t c;
    uint8_t dg[32];
    sha256_init(&c);
    sha256_update(&c, s_data, SIZE);
    sha256_final(dg, &c);
    memcpy(&p[1], dg, 20);
    rf_frame_t f;
    rf_build_frame(&f, 1, RF_MSG_BLOB_END, 2, RF_FLAG_ACK_REQ, p, sizeof(p));
    assert(remote_blob_handle_frame(&f) && s_ack.payload[1] == RF_BLOB_OK && !remote_blob_active());
    assert(memcmp(s_file, s_data, SIZE) == 0);
}

int main(void) {
    static char path[] = "/tmp/test_remote_blob.XXXXXX";
    close(mkstemp(path));
    remote_blob_kind_t k = { .kind = 0x77, .path = path, .accept = accept_any, .install = install };
    remote_blob_register(&k);
    for (uint32_t i = 0; i < SIZE; i++) s_data[i] = (uint8_t)(rand() >> 3);
    static const uint32_t sizes[] = { RF_LARGE_DATA_BYTES, RF_OTA_DATA_BYTES };
    for (int s = 0; s < 2; s++) {
        start();
        transfer(0, sizes[s], UINT32_MAX);
        end();
        /* cut by silence, resumed */
        start();
        uint32_t had = transfer(0, sizes[s], 2000);
        s_now += 60000;
        remote_blob_tick(s_now);
        assert(!remote_blob_active());
        start();
        uint32_t resume = s ? rf_get_resume(s_ack.payload) : rf_get_large_resume(s_ack.payload);
        assert(resume == had && (s ? rf_get_large_resume(s_ack.payload) : rf_get_resume(s_ack.payload)) == 0);
        transfer(resume, sizes[s], UINT32_MAX);
        end();
        /* cut, then the other size */
        start();
        transfer(0, sizes[s], 1000);
        transfer(0, sizes[!s], UINT32_MAX);
        end();
    }
    assert(s_installed == 6 && access(path, F_OK) != 0);
    printf("[+] test_remote_blob: any order, losses, resume, both sizes\n");
    return 0;
}
