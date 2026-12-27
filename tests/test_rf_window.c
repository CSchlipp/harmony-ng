/* The windowed sender (rf_send_windowed) against a radio with the CC2544's queue: it must never
 * overflow the queue (a refused frame costs a rewind), recover from a lost frame, count past
 * 65535 chunks (transfers above 1.7 MB), fall back to the fixed pace with a radio that does
 * not report deliveries, and leave the fixed pace when the reports only came late. Large frames:
 * as they come, over a loss, and small ones for a remote whose radio has none. Runs the real
 * hub_rf sources (main renamed), /dev/rfspi is a socket pair. */
#undef main
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "rf_ota.h"
#include "rf_spi.h"
#include "rf_state.h"

#define RADIO_QUEUE 7
static int s_fd = -1;
static volatile int s_reports = 1;
static volatile int s_few; /* without s_reports: this many reports, then none again */
static volatile uint32_t s_total, s_contig, s_lose, s_refused, s_bad;
static int s_failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("  [FAIL] " __VA_ARGS__); printf("\n"); s_failures++; } } while (0)

static void deliver(const uint8_t *q) {
    uint8_t r[32] = {0x20, 1, 0x42};
    if (s_reports || (s_few && s_contig > 100 && s_few-- > 0)) send(s_fd, r, sizeof(r), 0);
    uint32_t idx = (s_contig & ~0xFFFu) | (q[2] & 0x0F) | (uint32_t)q[3] << 4;
    if (idx > s_contig + 2048 && idx >= 0x1000) idx -= 0x1000;
    else if (idx + 2048 < s_contig) idx += 0x1000;
    if (s_lose && idx == s_lose) { s_lose = 0; return; } /* taken by the radio, never read */
    if (idx == s_contig) {
        uint32_t v;
        memcpy(&v, &q[4], 4);
        if (v != idx) s_bad++;
        s_contig++;
    }
    if (q[2] & RF_OTA_HDR_ACK) {
        rf_frame_t ack;
        rf_build_ack(&ack, 1, q[2] & 0x0F, 0);
        rf_put_contig(ack.payload, s_contig);
        ack.payload[4] = RF_OTA_WINDOWED;
        uint8_t a[32] = {0x20, 1, 0x12, 1, (uint8_t)(0x40 | (q[2] & 0x0F)), RF_MSG_ACK, RF_FLAG_IS_ACK};
        memcpy(&a[7], ack.payload, sizeof(ack.payload));
        send(s_fd, a, sizeof(a), 0);
    }
}

static void *radio(void *arg) {
    (void)arg;
    static uint8_t q[RADIO_QUEUE][30];
    int n = 0;
    for (;;) {
        uint8_t b[64];
        ssize_t r;
        while ((r = recv(s_fd, b, sizeof(b), MSG_DONTWAIT)) > 0) {
            if (r < 30 || b[0] != 0x12) continue;
            if (n == RADIO_QUEUE) {
                uint8_t nak[7] = {0x10, 1, 0x8F, 0x12, b[3], 0x05, 0};
                send(s_fd, nak, sizeof(nak), 0);
                s_refused++;
            } else memcpy(q[n++], b, 30);
        }
        if (r == 0) return NULL;
        if (n) {
            uint8_t f[30];
            memcpy(f, q[0], 30);
            memmove(q[0], q[1], (size_t)(--n) * 30);
            deliver(f);
        }
        usleep(s_reports ? 20 : 1000);
    }
}

/* the dongle's bulk channel (the linker sends hub_rf's calls here) */
static int s_large, s_large_dead;
static volatile uint32_t s_large_got;
bool __wrap_rf_radio_large(void) { return s_large; }
int __wrap_rf_send_ota_large(uint8_t slot, uint32_t idx, bool ack_req, const uint8_t *data, size_t len) {
    if (s_large_dead) return idx < 40; /* fills up, nobody takes it */
    if (s_lose && idx == s_lose) { s_lose = 0; return 1; }
    static bool have[70001]; /* kept over a gap, as the remote does */
    uint32_t v;
    memcpy(&v, data, 4);
    if (v != idx || len > RF_LARGE_DATA_BYTES) s_bad++;
    s_large_got += !have[idx];
    have[idx] = true;
    while (have[s_contig]) s_contig++;
    if (ack_req) {
        rf_frame_t ack;
        rf_build_ack(&ack, 1, idx & 0x0F, 0);
        rf_put_contig(ack.payload, s_contig);
        ack.payload[4] = RF_OTA_WINDOWED;
        ota_note_chunk_ack(slot, ack.payload);
    }
    return 1;
}

static uint8_t s_slot = 1;
static bool transfer(uint32_t chunks) {
    FILE *f = tmpfile();
    uint8_t c[RF_LARGE_DATA_BYTES] = {0}, start[25] = {0};
    size_t bytes = s_large && !s_large_dead ? RF_LARGE_DATA_BYTES : RF_OTA_DATA_BYTES;
    if (s_large) rf_put_large_resume(start, 0);
    for (uint32_t i = 0; i < chunks; i++) { memcpy(c, &i, 4); fwrite(c, 1, bytes, f); }
    char err[128] = "";
    s_contig = 0; s_refused = 0; s_bad = 0;
    bool ok = rf_send_windowed(f, s_slot, start, chunks * (uint32_t)bytes, NULL, "test", err, sizeof(err));
    if (!ok) printf("  %s\n", err);
    fclose(f);
    return ok;
}

static void *reports_later(void *arg) {
    (void)arg;
    usleep(150000); /* after the sender's 100 ms without a report */
    s_reports = 1;
    return NULL;
}

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

int main(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) return 1;
    g_rf_fd = sv[0];
    s_fd = sv[1];
    pthread_t a, b;
    pthread_create(&a, NULL, radio, NULL);
    pthread_create(&b, NULL, rx_worker, NULL);

    s_large = s_large_dead = 1;
    CHECK(transfer(400) && s_contig == 400 && !s_large_got, "no small frames for a radio without large ones");
    s_large = 0;
    s_lose = 5000;
    CHECK(transfer(70000), "70000 chunks did not arrive");
    CHECK(s_contig == 70000 && !s_bad, "remote has %u chunks, %u wrong", s_contig, s_bad);
    CHECK(s_refused == 0, "%u frames refused by the full radio queue", s_refused);
    s_reports = 0;
    CHECK(transfer(400), "a radio without delivery reports: no fixed pace");
    CHECK(s_refused == 0, "fixed pace: %u frames refused", s_refused);
    /* the first report after 150 ms: 3000 chunks at the fixed 3 ms would take 9 s */
    pthread_t c;
    pthread_create(&c, NULL, reports_later, NULL);
    double t0 = now_s();
    CHECK(transfer(3000), "reports from 150 ms on: did not arrive");
    double el = now_s() - t0;
    pthread_join(c, NULL);
    CHECK(el < 4.0, "reports from 150 ms on: %.1f s, still at the fixed pace", el);

    /* three reports in the middle, then none (refused frames count as reports too): the fixed pace
     * must come back, without it 6 frames go out per 100 ms */
    s_reports = 0;
    s_few = 3;
    t0 = now_s();
    CHECK(transfer(400), "a few reports, then none: did not arrive");
    el = now_s() - t0;
    CHECK(s_few == 0 && el < 3.5, "a few reports, then none: %.1f s, not back at the fixed pace", el);

    s_slot = 2; /* slot 1 gets no new try for a while */
    s_large = 1;
    s_large_dead = 0;
    s_lose = 5000;
    uint64_t tl0 = get_monotonic_ms();
    CHECK(transfer(70000), "70000 large chunks did not arrive");
    CHECK(get_monotonic_ms() - tl0 < 900, "a lost large chunk waited for the timeout");
    CHECK(s_large_got == 70000 && !s_bad, "large: %u chunks, %u wrong", s_large_got, s_bad);

    printf(s_failures ? "test_rf_window: %d FAILED\n" : "test_rf_window: OK\n", s_failures);
    fflush(stdout);
    _exit(s_failures != 0);
}
