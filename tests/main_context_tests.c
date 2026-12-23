/* Idle sources are added from other threads: the store's thread hands a loaded object to
 * the main one this way, while the main loop is running. A source that the loop can see
 * has to be filled in. Its memory is often that of a source that has just been removed, so
 * a half made one calls that one's callback with that one's data once more. */
#include "config.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "ntb-main-context.h"
#ifdef _WIN32
#include "ntb-win32.h"
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(EXIT_FAILURE); } } while (0)

#define N_THREADS 4
#define N_SOURCES 50000 /* added by each thread */
#define TIME_LIMIT_US (30 * UINT64_C(1000000))

/* What a source is added with: it names the callback that it was added with. */
struct added {
        ntb_main_context_idle_callback callback;
        bool come;
};

static struct added added[N_THREADS][N_SOURCES];
static struct ntb_main_context *mc;
static int n_come;

static pthread_mutex_t finished_mutex = PTHREAD_MUTEX_INITIALIZER;
static int n_finished;

static void
come(struct ntb_main_context_source *source,
     struct added *data,
     ntb_main_context_idle_callback callback)
{
        CHECK(data->callback == callback);
        CHECK(!data->come);
        data->come = true;
        n_come++;
        ntb_main_context_remove_source(source);
}

static void
first_cb(struct ntb_main_context_source *source,
         void *user_data)
{
        come(source, user_data, first_cb);
}

static void
second_cb(struct ntb_main_context_source *source,
          void *user_data)
{
        come(source, user_data, second_cb);
}

static void *
add_sources(void *user_data)
{
        struct added *data = user_data;
        int i;

        for (i = 0; i < N_SOURCES; i++)
                ntb_main_context_add_idle(mc, data[i].callback, data + i);

        pthread_mutex_lock(&finished_mutex);
        n_finished++;
        pthread_mutex_unlock(&finished_mutex);

        return NULL;
}

/* A thread may still be waiting to wake the loop when its last source has come. */
static bool
all_finished(void)
{
        bool result;

        pthread_mutex_lock(&finished_mutex);
        result = n_finished == N_THREADS;
        pthread_mutex_unlock(&finished_mutex);

        return result;
}

int
main(void)
{
        pthread_t threads[N_THREADS];
        uint64_t end;
        int t, i;

#ifdef _WIN32
        CHECK(ntb_win32_init());
#endif

        mc = ntb_main_context_new();

        for (t = 0; t < N_THREADS; t++) {
                for (i = 0; i < N_SOURCES; i++)
                        added[t][i].callback = i % 2 ? second_cb : first_cb;

                CHECK(!pthread_create(threads + t, NULL, add_sources, added[t]));
        }

        end = ntb_main_context_get_monotonic_clock(mc) + TIME_LIMIT_US;

        while ((n_come < N_THREADS * N_SOURCES || !all_finished()) &&
               ntb_main_context_get_monotonic_clock(mc) < end)
                ntb_main_context_poll(mc);

        /* Every source has come, and none of them twice: that stops above */
        CHECK(n_come == N_THREADS * N_SOURCES);
        CHECK(all_finished());

        for (t = 0; t < N_THREADS; t++)
                pthread_join(threads[t], NULL);

        ntb_main_context_free(mc);

        return EXIT_SUCCESS;
}
