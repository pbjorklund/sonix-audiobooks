#include "folder_sizes.h"

#include "gui.h"
#include "src/system/core/storage_size.h"

#include <pthread.h>
#include <stdlib.h>
#include <sys/resource.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static folder_sizes_t *pending;
static bool started;
static unsigned serial;

static bool cancelled(void *user) {
	return ((const folder_sizes_t *)user)->serial != __atomic_load_n(&serial, __ATOMIC_RELAXED);
}

static void deliver(void *user) {
	folder_sizes_t *job = user;
	if (!cancelled(job)) job->done(job);
	free(job);
}

static void *measure(void *user) {
	(void)user;
	setpriority(PRIO_PROCESS, 0, 10);
	for (;;) {
		pthread_mutex_lock(&lock);
		while (!pending) pthread_cond_wait(&ready, &lock);
		folder_sizes_t *job = pending;
		pending = NULL;
		pthread_mutex_unlock(&lock);
		for (int i = 0; i < job->count && !cancelled(job); i++) {
			folder_size_row_t *row = &job->rows[i];
			if (row->path[0]) row->measured = storage_folder_size(row->path, &row->bytes, cancelled, job);
		}
		if (cancelled(job) || !gui_post(deliver, job)) free(job);
	}
	return NULL;
}

folder_sizes_t *folder_sizes_create(int count, void (*done)(const folder_sizes_t *)) {
	if (count <= 0 || count > 2000 || !done) return NULL;
	folder_sizes_t *job = calloc(1, sizeof(*job) + (size_t)count * sizeof(*job->rows));
	if (job) { job->count = count; job->done = done; }
	return job;
}

unsigned folder_sizes_submit(folder_sizes_t *job) {
	if (!job) return 0;
	pthread_mutex_lock(&lock);
	if (!started) {
		pthread_t thread;
		started = pthread_create(&thread, NULL, measure, NULL) == 0;
		if (started) pthread_detach(thread);
	}
	unsigned id = 0;
	if (started) {
		id = job->serial = __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED);
		free(pending);
		pending = job;
		pthread_cond_signal(&ready);
	} else free(job);
	pthread_mutex_unlock(&lock);
	return id;
}

void folder_sizes_cancel(unsigned id) {
	if (id) __atomic_compare_exchange_n(&serial, &id, id + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}
