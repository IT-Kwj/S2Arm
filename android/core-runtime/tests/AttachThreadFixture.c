// Host-only pthread driver. Uses the production private services status ABI.
#include "services_abi.h"
#include <pthread.h>
#include <stdint.h>
#include <string.h>

typedef int (*attach_fn)(uint64_t, struct s2a_android_services_status *);
typedef int (*observe_fn)(uint64_t, int);
struct attach_result {
    int first, repeated, observation, reserved;
    struct s2a_android_services_status first_status, repeated_status;
};
// 八条线程要同时活着：托管线程号（ManagedThreadId）在线程退出后会被回收给下一条新线程，先跑完的一条退出后
//   后起的一条可能拿到同一个号，测试的「每条 pthread 有不同的托管线程身份」就时红时绿（12-18 门禁 runtime-host
//   先红后绿；attach-stop 场景本机原样 30 次红 1、改成一条退出再起下一条 10 次红 10、加等齐后 100 次全绿）。每条做完挂接与观察后在这里等，到齐（或主线程起线程失败、放行）才退出。
struct attach_gate {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    uint32_t arrived, expected;
};
static void gate_arrive_and_wait(struct attach_gate *g) {
    pthread_mutex_lock(&g->mu);
    if (++g->arrived >= g->expected) pthread_cond_broadcast(&g->cv);
    while (g->arrived < g->expected) pthread_cond_wait(&g->cv, &g->mu);
    pthread_mutex_unlock(&g->mu);
}
static void gate_release(struct attach_gate *g, uint32_t expected) {   // 起线程失败：只等已起的那几条
    pthread_mutex_lock(&g->mu);
    g->expected = expected;
    pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->mu);
}
struct attach_job {
    struct attach_gate *gate;
    attach_fn attach;
    observe_fn observe;
    uint64_t session;
    struct attach_result *result;
};
_Static_assert(sizeof(struct attach_result) == 64, "fixture result ABI");

static void *attach_pthread(void *opaque) {
    struct attach_job *job = opaque;
    struct attach_result *result = job->result;
    result->first_status.size = sizeof(result->first_status);
    result->first_status.version = S2A_ANDROID_SERVICES_ABI;
    // This is this newly created native pthread's FIRST managed callback. The
    // observer runs afterwards so it cannot pre-attach the thread for the test.
    result->first = job->attach(job->session, &result->first_status);
    result->observation = job->observe(job->session, result->first);
    result->repeated_status.size = sizeof(result->repeated_status);
    result->repeated_status.version = S2A_ANDROID_SERVICES_ABI;
    result->repeated = job->attach(job->session, &result->repeated_status);
    gate_arrive_and_wait(job->gate);
    return NULL;
}

int s2a_test_attach_pthreads(attach_fn attach, observe_fn observe, uint64_t session,
                           struct attach_result *results, uint32_t count) {
    if (!attach || !observe || !results || count == 0 || count > 8) return -1;
    pthread_t threads[8];
    struct attach_job jobs[8];
    uint32_t started = 0;
    int error = 0;
    struct attach_gate gate = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, count};
    memset(results, 0, count * sizeof(*results));
    for (; started < count; started++) {
        jobs[started] = (struct attach_job){&gate, attach, observe, session, &results[started]};
        error = pthread_create(&threads[started], NULL, attach_pthread, &jobs[started]);
        if (error) break;
    }
    if (error) gate_release(&gate, started);
    for (uint32_t i = 0; i < started; i++) {
        int joined = pthread_join(threads[i], NULL);
        if (joined && !error) error = joined;
    }
    return error;
}
