/* The deferral protocol's C binding (W-170, option 1): an opaque deferrer
 * with out-of-line verbs.
 *
 * C sees only erased boundaries. A handle is two words, a function and its
 * data, returned in registers on x86-64 and AArch64 (through memory on
 * i386). Running a handle passes the driver's deferrer; a function either
 * returns the next handle or adds to the deferrer's list and returns what
 * runs now. A deferral node is visible, because C embeds it in its own
 * operation states: its size and alignment are part of the binding. The
 * deferrer itself is opaque, and its verbs are calls, one per push, made at
 * fork sites only. Typed following stays in C++.
 *
 * Correspondence with the C++ side (checked by th_c.cpp): th_handle is
 * th::erased_handle, th_deferral is th::deferral, a th_deferrer* is a
 * th::deferrer&, and a th_handle_fn has the ABI of erased_handle's fn_t.
 * Calling one through the other's type is an ABI guarantee of this binding,
 * not something C++ promises.
 */
#ifndef TH_C_H
#define TH_C_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct th_deferrer th_deferrer;
typedef struct th_handle   th_handle;
typedef th_handle (*th_handle_fn)(void* data, th_deferrer* d);

struct th_handle {
    th_handle_fn fn; /* null: nothing to run */
    void*        data;
};

typedef struct th_deferral {
    struct th_deferral* next;
    th_handle           then;
} th_deferral;

/* Add n to the driver's list: front, for work that holds something others
   wait on; back, for fairness and yields. n lives until its handle has run. */
void th_push_back(th_deferrer* d, th_deferral* n);
void th_push_front(th_deferrer* d, th_deferral* n);

/* The token of the resource the driver runs, or null for unknown. */
const void* th_context(const th_deferrer* d);

/* A C entry point is a driver: run h, then everything it defers, until
   nothing is left. */
void th_run(th_handle h);

#ifdef __cplusplus
}
#endif

#endif
