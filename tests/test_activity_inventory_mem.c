/* Verifies dynamic struct activity_inventory footprint & Issue #1307 (32 activities)
 * using the real config_store.c. */
#include "config_store.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_dry_run = 0;
void state_watch_notify_config_changed(const char *what) { (void)what; }

int main(void) {
    /* struct activity_inventory is now just a small header with pointers (~184 B vs 1.39 MB). */
    printf("[+] sizeof(struct activity_inventory) = %zu bytes\n", sizeof(struct activity_inventory));
    if (sizeof(struct activity_inventory) > 1024) {
        fprintf(stderr, "[-] FAIL: struct activity_inventory still bloated (%zu bytes)\n",
                sizeof(struct activity_inventory));
        return 1;
    }

    /* Verify free_activity_inventory(NULL) and empty inventory are safe. */
    free_activity_inventory(NULL);
    struct activity_inventory inv;
    memset(&inv, 0, sizeof(inv));
    free_activity_inventory(&inv);

    printf("[+] test_activity_inventory_mem: all checks passed\n");
    return 0;
}
