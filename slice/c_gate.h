/* A serial gate and a leaf written in C against the deferral protocol's C
 * binding (th_c.h): what a C library on the protocol looks like.
 */
#ifndef C_GATE_H
#define C_GATE_H

#include "th_c.h"

#include <stdatomic.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct c_gate_waiter {
    struct c_gate_waiter* next;
    th_handle             admit; /* start the protected work */
} c_gate_waiter;

typedef struct c_gate {
    atomic_flag     mu;
    bool            held;
    c_gate_waiter*  head;
    c_gate_waiter** tail;
} c_gate;

void c_gate_init(c_gate* g);
/* True if w holds the gate now; otherwise w is queued. */
bool c_gate_acquire(c_gate* g, c_gate_waiter* w);
/* Release, and continue with r: with a waiter queued, the waiter holds the
   gate now, r is deferred to the back of d's list in node (the releaser's),
   and the waiter's admission runs now; otherwise r runs now. seq<back>(W, R),
   in C: the C++ gates' release before they stopped returning W, kept as the
   measurement of the binding's costs. A release inside a launch leaves W in
   the launcher's node, which checks_leftover.cpp shows is unsound. */
th_handle c_gate_release(c_gate* g, th_deferrer* d, th_deferral* node, th_handle r);
bool      c_gate_idle(c_gate* g);

/* A leaf: its start is an erased handle's function. It writes v to dest and
   completes. */
typedef struct c_leaf_op {
    th_handle complete;
    int*      dest;
    int       v;
} c_leaf_op;
th_handle c_leaf_start(void* op, th_deferrer* d);

#ifdef __cplusplus
}
#endif

#endif
