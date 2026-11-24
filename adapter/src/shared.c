#include "shared.h"

#include <string.h>

#include "hardware/sync.h"

shared_t g_shared;
static spin_lock_t* lock;
static uint32_t saved_irq;

void shared_init(void) {
    memset(&g_shared, 0, sizeof g_shared);
    lock = spin_lock_init(spin_lock_claim_unused(true));
}

void shared_lock(void) {
    uint32_t s = spin_lock_blocking(lock);
    saved_irq = s;  // only the lock holder touches this
}

void shared_unlock(void) {
    spin_unlock(lock, saved_irq);
}
