/* Pictures from the Hub (remote_picture.c): shown and drawn, too large or no JPEG refused, a close by
 * the user refuses the stream's next pictures until it stops, a view without new pictures ends. */
#include "remote_picture.h"
#include "remote_blob.h"
#include "remote_fb.h"

#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>

uint16_t g_backbuffer[FB_WIDTH * FB_HEIGHT];
volatile bool g_screen_dirty;
volatile sig_atomic_t g_wake_requested;
time_t g_last_activity_time;
static uint64_t s_now = 100000;
static bool s_good = true;
static const remote_blob_kind_t *s_kind;

uint64_t get_monotonic_ms(void) { return s_now; }
void link_tx_wake(void) {}
void remote_blob_register(const remote_blob_kind_t *k) { s_kind = k; }
bool fb_decode_jpeg(const char *path, uint16_t *out) {
    (void)path;
    for (int i = 0; s_good && i < FB_WIDTH * FB_HEIGHT; i++) out[i] = 0x1234;
    return s_good;
}

/* 48x32, red for two pictures and then blue: ffmpeg -c:v mpeg1video -bf 0 -g 3 -q:v 2. The first picture, the rest */
static const uint8_t k_mpeg_first[] = {
    0x00, 0x00, 0x01, 0xb3, 0x03, 0x00, 0x20, 0x13, 0xff, 0xff, 0xe0, 0x18, 0x00, 0x00, 0x01, 0xb8, 0x00,
    0x08, 0x00, 0x40, 0x00, 0x00, 0x01, 0x00, 0x00, 0x0f, 0xff, 0xf8, 0x00, 0x00, 0x01, 0x01, 0x13, 0xf2,
    0x14, 0xa5, 0x2f, 0x99, 0xbf, 0x70, 0xb9, 0x4a, 0x52, 0x22, 0xe5, 0x29, 0x48, 0x88, 0x00, 0x00, 0x01,
    0x02, 0x13, 0xf2, 0x14, 0xa5, 0x2f, 0x99, 0xbf, 0x70, 0xb9, 0x4a, 0x52, 0x22, 0xe5, 0x29, 0x48, 0x88
};
static const uint8_t k_mpeg_rest[] = {
    0x00, 0x00, 0x01, 0x00, 0x00, 0x57, 0xff, 0xf8, 0x80, 0x00, 0x00, 0x01, 0x01, 0x12, 0x76, 0x70, 0x00,
    0x00, 0x01, 0x02, 0x12, 0x76, 0x70, 0x00, 0x00, 0x01, 0xb3, 0x03, 0x00, 0x20, 0x13, 0xff, 0xff, 0xe0,
    0x18, 0x00, 0x00, 0x01, 0xb8, 0x00, 0x08, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x0f, 0xff, 0xf8,
    0x00, 0x00, 0x01, 0x01, 0x13, 0xf9, 0x45, 0x29, 0x4b, 0xf7, 0x0b, 0xcd, 0xb9, 0x4a, 0x52, 0x22, 0xe5,
    0x29, 0x48, 0x88, 0x00, 0x00, 0x01, 0x02, 0x13, 0xf9, 0x45, 0x29, 0x4b, 0xf7, 0x0b, 0xcd, 0xb9, 0x4a,
    0x52, 0x22, 0xe5, 0x29, 0x48, 0x88, 0x00, 0x00, 0x01, 0x00, 0x00, 0x57, 0xff, 0xf8, 0x80, 0x00, 0x00,
    0x01, 0x01, 0x12, 0x76, 0x70, 0x00, 0x00, 0x01, 0x02, 0x12, 0x76, 0x70
};

/* decoded on a thread of its own */
#define WAIT(cond) do { for (int i_ = 0; !(cond) && i_ < 2000; i_++) usleep(1000); assert(cond); } while (0)
static uint8_t put_data(const void *data, size_t len) {
    uint8_t detail = 0;
    FILE *f = fopen("/tmp/test_remote_picture.jpg", "w");
    assert(f);
    fwrite(data, 1, len, f);
    fclose(f);
    return s_kind->install("/tmp/test_remote_picture.jpg", &detail);
}
static uint8_t put(void) { return put_data("a JPEG", 6); }

static uint16_t shown(int x, int y) {
    remote_picture_draw();
    return g_backbuffer[y * FB_WIDTH + x];
}

static void test_mpeg(void) {
    assert(put_data(k_mpeg_rest, sizeof(k_mpeg_rest)) == RF_BLOB_OK); /* no beginning: refused */
    assert(put_data(k_mpeg_first, sizeof(k_mpeg_first)) == RF_BLOB_INSTALL_FAILED);
    assert(put_data(k_mpeg_first, sizeof(k_mpeg_first)) == RF_BLOB_OK);
    WAIT(remote_picture_active());
    int x = FB_WIDTH / 2, y = FB_HEIGHT / 2; /* twice the size, in the middle */
    uint16_t c = shown(x, y);
    assert(c >> 11 > 28 && (c & 31) < 3 && shown(x - 48, y - 32) == c && shown(x + 47, y + 31) == c);
    assert(shown(x - 49, y) == 0 && shown(x, y + 32) == 0);
    assert(put_data(k_mpeg_rest, sizeof(k_mpeg_rest)) == RF_BLOB_OK);
    WAIT((shown(x, y) & 31) > 28 && shown(x, y) >> 11 < 3);
    uint8_t wide[sizeof(k_mpeg_first)];
    memcpy(wide, k_mpeg_first, sizeof(wide));
    wide[4] = 0xff; /* 4083 pixels wide */
    assert(put_data(wide, sizeof(wide)) == RF_BLOB_OK && put() == RF_BLOB_INSTALL_FAILED);
    s_now += 16000;
    remote_picture_tick();
    assert(!remote_picture_active());
}

int main(void) {
    remote_picture_init();
    assert(s_kind && s_kind->kind == RF_BLOB_KIND_PICTURE && !remote_picture_active() && !remote_picture_close());
    assert(s_kind->accept(RF_BLOB_FMT_TAR, 100, 1) == RF_BLOB_BAD_KIND);
    assert(s_kind->accept(RF_BLOB_FMT_RAW, RF_PICTURE_MAX_BYTES + 1, 1) == RF_BLOB_TOO_LARGE);
    assert(s_kind->accept(RF_BLOB_FMT_RAW, 9000, 1) == RF_BLOB_OK);
    s_good = false;
    assert(put() == RF_BLOB_OK); /* its fault is the next one's answer */
    assert(put() == RF_BLOB_INSTALL_FAILED && !remote_picture_active() && !g_wake_requested);
    s_good = true;
    assert(put() == RF_BLOB_OK);
    WAIT(remote_picture_active() && g_wake_requested);
    remote_picture_draw();
    assert(g_backbuffer[0] == 0x1234 && g_backbuffer[FB_WIDTH * FB_HEIGHT - 1] == 0x1234);
    g_wake_requested = 0;
    s_now += 14000;
    remote_picture_tick();
    assert(remote_picture_active() && put() == RF_BLOB_OK && put() == RF_BLOB_OK && !g_wake_requested);
    usleep(50000);
    s_now += 14000;
    remote_picture_tick();
    assert(remote_picture_active());

    assert(remote_picture_close() && !remote_picture_active());
    for (int i = 0; i < 5; i++) {
        s_now += 3000; /* the Hub goes on: refused as long as it does */
        assert(s_kind->accept(RF_BLOB_FMT_RAW, 9000, 1) == RF_BLOB_CLOSED);
    }
    assert(put() == RF_BLOB_OK); /* one that was on its way does not open the view again */
    usleep(50000);
    assert(!remote_picture_active());
    s_now += 6000;
    assert(s_kind->accept(RF_BLOB_FMT_RAW, 9000, 1) == RF_BLOB_OK);

    assert(put() == RF_BLOB_OK);
    WAIT(remote_picture_active());
    s_now += 16000;
    remote_picture_tick();
    assert(!remote_picture_active());
    assert(s_kind->accept(RF_BLOB_FMT_RAW, 9000, 1) == RF_BLOB_OK); /* a view that ended by itself refuses nothing */
    test_mpeg();
    printf("[+] test_remote_picture: all passed\n");
    return 0;
}
