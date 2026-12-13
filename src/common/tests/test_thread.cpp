/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of threads and their synchronisation: locks, events, conditions,
 * the queue and joins, with their timeouts and error messages.
 */

#include <time.h>
#include <unistd.h>

#include <common/sp_test.h>
#include <common/sp_thread.h>

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary origin.
 */

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief State shared by the worker threads of the tests.
 */

struct shared {
	struct sp_lock *lock;
	struct sp_event *event;
	struct sp_cond *cond;
	struct sp_queue *queue;
	int counter;
	bool ready;
	const char *name; /**< Name the worker saw for itself. */
};

/**
 * @brief Increments the counter many times under the lock.
 *
 * @param ctx  The struct shared.
 */

static void count_up(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);
	int i;

	for (i = 0; i < 100000; i++) {
		sp_lock_acquire(sh->lock);
		sh->counter++;
		sp_lock_release(sh->lock);
	}

	sh->name = sp_thread_name(sp_thread_current());
}

/**
 * @brief Sleeps a little, then sets the event.
 *
 * @param ctx  The struct shared.
 */

static void set_later(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);

	usleep(200000);
	sp_event_set(sh->event);
}

/**
 * @brief Sleeps a little, then notifies the condition.
 *
 * @param ctx  The struct shared.
 */

static void notify_later(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);

	usleep(100000);
	sp_cond_acquire(sh->cond);
	sh->ready = true;
	sp_cond_notify_all(sh->cond);
	sp_cond_release(sh->cond);
}

/**
 * @brief Puts three items in the queue, the last one after a delay.
 *
 * @param ctx  The struct shared.
 */

static void produce(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);

	sp_queue_put(sh->queue, (void *)("a"));
	sp_queue_put(sh->queue, NULL);
	usleep(100000);
	sp_queue_put(sh->queue, (void *)("c"));
}

/**
 * @brief Waits for the event; used to test joins that time out.
 *
 * @param ctx  The struct shared.
 */

static void wait_event(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);

	sp_event_wait(sh->event, SP_NO_TIMEOUT);
}

/**
 * @brief Locks: mutual exclusion, timeouts and release errors.
 */

static void test_locks(void)
{
	struct shared sh = { .lock = sp_lock_new() };
	struct sp_thread *a, *b;
	struct sp_rlock *rlock = sp_rlock_new();
	double start;

	a = sp_thread_spawn(count_up, &sh, "counter-a", false);
	b = sp_thread_spawn(count_up, &sh, NULL, false);
	SP_EXPECT(a && b);
	SP_EXPECT(sp_thread_join_timeout(a, SP_NO_TIMEOUT));
	SP_EXPECT(sp_thread_join_timeout(b, SP_NO_TIMEOUT));
	SP_EXPECT_INT(sh.counter, 200000);
	SP_EXPECT(!sp_thread_is_alive(a));
	SP_EXPECT_STR(sp_thread_name(a), "counter-a");
	SP_EXPECT(sp_startswith(sp_thread_name(b), "Thread-"));

	sp_lock_acquire(sh.lock);
	SP_EXPECT(sp_lock_locked(sh.lock));
	SP_EXPECT(!sp_lock_acquire_timeout(sh.lock, 0));
	start = now();
	SP_EXPECT(!sp_lock_acquire_timeout(sh.lock, 0.2));
	SP_EXPECT(now() - start >= 0.19 && now() - start < 1);
	SP_EXPECT(sp_lock_release(sh.lock) == 0);
	SP_EXPECT(sp_lock_acquire_timeout(sh.lock, 0));
	SP_EXPECT(sp_lock_release(sh.lock) == 0);
	SP_EXPECT(sp_lock_release(sh.lock) < 0 && sp_err_is(&RuntimeError));
	SP_EXPECT_STR(sp_err_msg(), "release unlocked lock");
	sp_err_clear();

	sp_rlock_acquire(rlock);
	sp_rlock_acquire(rlock);
	SP_EXPECT(sp_rlock_release(rlock) == 0);
	SP_EXPECT(sp_rlock_release(rlock) == 0);
	SP_EXPECT(sp_rlock_release(rlock) < 0);
	SP_EXPECT_STR(sp_err_msg(), "cannot release un-acquired lock");
	sp_err_clear();
}

/**
 * @brief Events and conditions, with and without timeouts.
 */

static void test_event_cond(void)
{
	struct shared sh = { .event = sp_event_new(), .cond = sp_cond_new() };
	struct sp_thread *t;
	double start;

	start = now();
	SP_EXPECT(!sp_event_wait(sh.event, 0.1));
	SP_EXPECT(now() - start >= 0.09);
	SP_EXPECT(!sp_event_is_set(sh.event));

	t = sp_thread_spawn(set_later, &sh, NULL, true);
	SP_EXPECT(sp_event_wait(sh.event, 5));
	SP_EXPECT(sp_event_is_set(sh.event));
	SP_EXPECT(sp_event_wait(sh.event, 0));
	sp_event_clear(sh.event);
	SP_EXPECT(!sp_event_is_set(sh.event));
	SP_EXPECT(sp_thread_join_timeout(t, 5));
	SP_EXPECT(sp_thread_daemon(t));

	SP_EXPECT(!sp_cond_wait(sh.cond, 0) && sp_err_is(&RuntimeError));
	SP_EXPECT_STR(sp_err_msg(), "cannot wait on un-acquired lock");
	sp_err_clear();
	SP_EXPECT(sp_cond_notify(sh.cond, 1) < 0);
	SP_EXPECT_STR(sp_err_msg(), "cannot notify on un-acquired lock");
	sp_err_clear();

	sp_cond_acquire(sh.cond);
	sp_cond_acquire(sh.cond);
	SP_EXPECT(!sp_cond_wait(sh.cond, 0.05) && !sp_err());
	t = sp_thread_spawn(notify_later, &sh, NULL, false);

	while (!sh.ready)
		SP_EXPECT(sp_cond_wait(sh.cond, 5));

	SP_EXPECT(sp_cond_release(sh.cond) == 0);
	SP_EXPECT(sp_cond_release(sh.cond) == 0);
	SP_EXPECT(sp_cond_release(sh.cond) < 0 && sp_err_is(&RuntimeError));
	sp_err_clear();
	SP_EXPECT(sp_thread_join_timeout(t, 5));
}

/**
 * @brief The FIFO queue: order, NULL items, timeouts.
 */

static void test_queue(void)
{
	struct shared sh = { .queue = sp_queue_new() };
	void *item = (void *)1;
	struct sp_thread *t;

	SP_EXPECT(!sp_queue_get(sh.queue, 0, &item) && !sp_err());
	SP_EXPECT(!sp_queue_get(sh.queue, 0.05, &item) && !sp_err());
	t = sp_thread_spawn(produce, &sh, NULL, false);
	SP_EXPECT(sp_queue_get(sh.queue, 5, &item));
	SP_EXPECT_STR(item, "a");
	SP_EXPECT(sp_queue_get(sh.queue, 5, &item));
	SP_EXPECT(item == NULL);
	SP_EXPECT(sp_queue_get(sh.queue, 5, &item));
	SP_EXPECT_STR(item, "c");
	SP_EXPECT_INT(sp_queue_len(sh.queue), 0);
	SP_EXPECT(sp_thread_join_timeout(t, 5));
}

/**
 * @brief Joins that time out, and the misuse errors of thread objects.
 */

static void test_threads(void)
{
	struct shared sh = { .event = sp_event_new() };
	struct sp_thread *t = sp_thread_new(wait_event, &sh, "waiter", true);
	double start;

	SP_EXPECT(!sp_thread_is_alive(t));
	SP_EXPECT(!sp_thread_join_timeout(t, 1) && sp_err_is(&RuntimeError));
	SP_EXPECT_STR(sp_err_msg(), "cannot join thread before it is started");
	sp_err_clear();

	SP_EXPECT(sp_thread_start(t) == 0);
	SP_EXPECT(sp_thread_is_alive(t));
	start = now();
	SP_EXPECT(!sp_thread_join_timeout(t, 0.2) && !sp_err());
	SP_EXPECT(now() - start >= 0.19 && now() - start < 1);
	SP_EXPECT(sp_thread_is_alive(t));
	sp_event_set(sh.event);
	SP_EXPECT(sp_thread_join_timeout(t, 5));
	SP_EXPECT(!sp_thread_is_alive(t));

	SP_EXPECT(sp_thread_start(t) < 0);
	SP_EXPECT_STR(sp_err_msg(), "threads can only be started once");
	sp_err_clear();

	SP_EXPECT_STR(sp_thread_name(sp_thread_current()), "MainThread");
	SP_EXPECT(sp_thread_current() == sp_thread_current());
	SP_EXPECT(!sp_thread_join_timeout(sp_thread_current(), 0));
	SP_EXPECT_STR(sp_err_msg(), "cannot join current thread");
	sp_err_clear();
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_locks);
	SP_RUN(test_event_cond);
	SP_RUN(test_queue);
	SP_RUN(test_threads);

	return sp_test_report();
}
