/* A serial gate and a leaf in C (c_gate.h). */
#include "c_gate.h"

#include <stddef.h>

static void lock(c_gate* g) {
    while (atomic_flag_test_and_set_explicit(&g->mu, memory_order_acquire)) {
    }
}
static void unlock(c_gate* g) { atomic_flag_clear_explicit(&g->mu, memory_order_release); }

void c_gate_init(c_gate* g) {
    atomic_flag_clear(&g->mu);
    g->held = false;
    g->head = NULL;
    g->tail = &g->head;
}

bool c_gate_acquire(c_gate* g, c_gate_waiter* w) {
    lock(g);
    if (!g->held) {
        g->held = true;
        unlock(g);
        return true;
    }
    w->next  = NULL;
    *g->tail = w;
    g->tail  = &w->next;
    unlock(g);
    return false;
}

th_handle c_gate_release(c_gate* g, th_deferrer* d, th_deferral* node, th_handle r) {
    lock(g);
    c_gate_waiter* w = g->head;
    if (w == NULL) {
        g->held = false;
    } else {
        g->head = w->next;
        if (g->head == NULL) {
            g->tail = &g->head;
        }
    }
    unlock(g);
    if (w == NULL) {
        return r;
    }
    node->then = r;
    th_push_back(d, node);
    return w->admit;
}

bool c_gate_idle(c_gate* g) {
    lock(g);
    bool i = !g->held && g->head == NULL;
    unlock(g);
    return i;
}

th_handle c_leaf_start(void* p, th_deferrer* d) {
    (void)d;
    c_leaf_op* op = (c_leaf_op*)p;
    *op->dest     = op->v;
    return op->complete;
}
