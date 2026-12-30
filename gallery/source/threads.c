// libnx starts every thread on the same core, so the video decoder's threads would share one.
// The linker sends pthread_create here (--wrap) to spread new threads over the three cores.
#include <pthread.h>
#include <stdlib.h>
#include <switch.h>

typedef struct { void *(*run)(void *); void *arg; int core; } Start;

int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*run)(void *), void *arg);

static void *spread(void *p) {
    const Start s = *(Start *)p;
    free(p);
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, s.core, 0x7);
    return s.run(s.arg);
}

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*run)(void *), void *arg) {
    static int next;
    Start *s = malloc(sizeof(*s));
    if (!s) return __real_pthread_create(t, a, run, arg);
    *s = (Start){ run, arg, __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED) % 3 };
    const int rc = __real_pthread_create(t, a, spread, s);
    if (rc) free(s);
    return rc;
}
