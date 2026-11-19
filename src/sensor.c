#include "syn.h"

void async_schedule_sensor(context_t* context, int i)
{
    if (context == NULL || context->workers == NULL || i < 0 || i >= context->n_workers) {
        return;
    }
    worker_t* w = context->workers[i];
    if (w == NULL || w->in_flight || w->orphaned) {
        return;
    }
    w->in_flight = 1;
    w->req.data = (void*) w;
    if (uv_queue_work(loop, &w->req, async_start_sensor, async_stop_sensor) != 0) {
        w->in_flight = 0;
    }
}

void async_start_sensor(uv_work_t* req_dyn)
{
    worker_t* d = (worker_t*) req_dyn->data;
    if (d == NULL) {
        return;
    }

    uv_lib_t lib;
    if (uv_dlopen(d->worker_name, &lib) != 0) {
        fprintf(stderr, "sensor dlopen error (%s): %s\n", d->worker_name, uv_dlerror(&lib));
        d->status = FAILURE_STATUS;
        return;
    }

    init_sensor_function sensor_init = NULL;
    if (uv_dlsym(&lib, "start", (void**) &sensor_init) != 0 || sensor_init == NULL) {
        fprintf(stderr, "sensor dlsym error (%s): %s\n", d->worker_name, uv_dlerror(&lib));
        d->status = FAILURE_STATUS;
        uv_dlclose(&lib);
        return;
    }

    d->status = (int) sensor_init(0, &d->worker_args);
    uv_dlclose(&lib);
}

void async_stop_sensor(uv_work_t* req, int status)
{
    (void) status;
    worker_t* w = (worker_t*) req->data;
    if (w == NULL) {
        return;
    }
    w->in_flight = 0;
    if (w->orphaned) {
        free(w->worker_args);
        free(w);
        return;
    }
    fprintf(stderr, "Sensor %s finished, status: %d\n", w->worker_name, w->status);
}
