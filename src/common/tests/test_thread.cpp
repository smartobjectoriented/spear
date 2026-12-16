/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	Lock *lock;
	Event *event;
	Cond *cond;
	Queue *queue;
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
		Lock::acquire(sh->lock);
		sh->counter++;
		Lock::release(sh->lock);
	}

	sh->name = (Thread::current())->get_name();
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
	Event::set(sh->event);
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
	Cond::acquire(sh->cond);
	sh->ready = true;
	sh->cond->notify_all();
	Cond::release(sh->cond);
}

/**
 * @brief Puts three items in the queue, the last one after a delay.
 *
 * @param ctx  The struct shared.
 */

static void produce(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);

	Queue::put(sh->queue, (void *)("a"));
	Queue::put(sh->queue, NULL);
	usleep(100000);
	Queue::put(sh->queue, (void *)("c"));
}

/**
 * @brief Waits for the event; used to test joins that time out.
 *
 * @param ctx  The struct shared.
 */

static void wait_event(void *ctx)
{
	struct shared *sh = static_cast<struct shared*>(ctx);

	Event::wait(sh->event, SP_NO_TIMEOUT);
}

/**
 * @brief Locks: mutual exclusion, timeouts and release errors.
 */

static void test_locks(void)
{
	struct shared sh = { .lock = Lock::create() };
	Thread *a, *b;
	Rlock *rlock = Rlock::create();
	double start;

	a = Thread::spawn(count_up, &sh, "counter-a", false);
	b = Thread::spawn(count_up, &sh, NULL, false);
	SP_EXPECT(a && b);
	SP_EXPECT(Thread::join_timeout(a, SP_NO_TIMEOUT));
	SP_EXPECT(Thread::join_timeout(b, SP_NO_TIMEOUT));
	SP_EXPECT_INT(sh.counter, 200000);
	SP_EXPECT(!Thread::is_alive(a));
	SP_EXPECT_STR(a->get_name(), "counter-a");
	SP_EXPECT(sp_startswith(b->get_name(), "Thread-"));

	Lock::acquire(sh.lock);
	SP_EXPECT(Lock::get_locked(sh.lock));
	SP_EXPECT(!Lock::acquire_timeout(sh.lock, 0));
	start = now();
	SP_EXPECT(!Lock::acquire_timeout(sh.lock, 0.2));
	SP_EXPECT(now() - start >= 0.19 && now() - start < 1);
	SP_EXPECT(Lock::release(sh.lock) == 0);
	SP_EXPECT(Lock::acquire_timeout(sh.lock, 0));
	SP_EXPECT(Lock::release(sh.lock) == 0);
	SP_EXPECT(Lock::release(sh.lock) < 0 && sp_err_is(&RuntimeError));
	SP_EXPECT_STR(sp_err_msg(), "release unlocked lock");
	sp_err_clear();

	Rlock::acquire(rlock);
	Rlock::acquire(rlock);
	SP_EXPECT(Rlock::release(rlock) == 0);
	SP_EXPECT(Rlock::release(rlock) == 0);
	SP_EXPECT(Rlock::release(rlock) < 0);
	SP_EXPECT_STR(sp_err_msg(), "cannot release un-acquired lock");
	sp_err_clear();
}

/**
 * @brief Events and conditions, with and without timeouts.
 */

static void test_event_cond(void)
{
	struct shared sh = { .event = Event::create(), .cond = Cond::create() };
	Thread *t;
	double start;

	start = now();
	SP_EXPECT(!Event::wait(sh.event, 0.1));
	SP_EXPECT(now() - start >= 0.09);
	SP_EXPECT(!Event::is_set(sh.event));

	t = Thread::spawn(set_later, &sh, NULL, true);
	SP_EXPECT(Event::wait(sh.event, 5));
	SP_EXPECT(Event::is_set(sh.event));
	SP_EXPECT(Event::wait(sh.event, 0));
	Event::clear(sh.event);
	SP_EXPECT(!Event::is_set(sh.event));
	SP_EXPECT(Thread::join_timeout(t, 5));
	SP_EXPECT(t->get_daemon());

	SP_EXPECT(!Cond::wait(sh.cond, 0) && sp_err_is(&RuntimeError));
	SP_EXPECT_STR(sp_err_msg(), "cannot wait on un-acquired lock");
	sp_err_clear();
	SP_EXPECT(Cond::notify(sh.cond, 1) < 0);
	SP_EXPECT_STR(sp_err_msg(), "cannot notify on un-acquired lock");
	sp_err_clear();

	Cond::acquire(sh.cond);
	Cond::acquire(sh.cond);
	SP_EXPECT(!Cond::wait(sh.cond, 0.05) && !sp_err());
	t = Thread::spawn(notify_later, &sh, NULL, false);

	while (!sh.ready)
		SP_EXPECT(Cond::wait(sh.cond, 5));

	SP_EXPECT(Cond::release(sh.cond) == 0);
	SP_EXPECT(Cond::release(sh.cond) == 0);
	SP_EXPECT(Cond::release(sh.cond) < 0 && sp_err_is(&RuntimeError));
	sp_err_clear();
	SP_EXPECT(Thread::join_timeout(t, 5));
}

/**
 * @brief The FIFO queue: order, NULL items, timeouts.
 */

static void test_queue(void)
{
	struct shared sh = { .queue = Queue::create() };
	void *item = (void *)1;
	Thread *t;

	SP_EXPECT(!Queue::get(sh.queue, 0, &item) && !sp_err());
	SP_EXPECT(!Queue::get(sh.queue, 0.05, &item) && !sp_err());
	t = Thread::spawn(produce, &sh, NULL, false);
	SP_EXPECT(Queue::get(sh.queue, 5, &item));
	SP_EXPECT_STR(item, "a");
	SP_EXPECT(Queue::get(sh.queue, 5, &item));
	SP_EXPECT(item == NULL);
	SP_EXPECT(Queue::get(sh.queue, 5, &item));
	SP_EXPECT_STR(item, "c");
	SP_EXPECT_INT(Queue::len(sh.queue), 0);
	SP_EXPECT(Thread::join_timeout(t, 5));
}

/**
 * @brief Joins that time out, and the misuse errors of thread objects.
 */

static void test_threads(void)
{
	struct shared sh = { .event = Event::create() };
	Thread *t = Thread::create(wait_event, &sh, "waiter", true);
	double start;

	SP_EXPECT(!Thread::is_alive(t));
	SP_EXPECT(!Thread::join_timeout(t, 1) && sp_err_is(&RuntimeError));
	SP_EXPECT_STR(sp_err_msg(), "cannot join thread before it is started");
	sp_err_clear();

	SP_EXPECT(Thread::start(t) == 0);
	SP_EXPECT(Thread::is_alive(t));
	start = now();
	SP_EXPECT(!Thread::join_timeout(t, 0.2) && !sp_err());
	SP_EXPECT(now() - start >= 0.19 && now() - start < 1);
	SP_EXPECT(Thread::is_alive(t));
	Event::set(sh.event);
	SP_EXPECT(Thread::join_timeout(t, 5));
	SP_EXPECT(!Thread::is_alive(t));

	SP_EXPECT(Thread::start(t) < 0);
	SP_EXPECT_STR(sp_err_msg(), "threads can only be started once");
	sp_err_clear();

	SP_EXPECT_STR((Thread::current())->get_name(), "MainThread");
	SP_EXPECT(Thread::current() == Thread::current());
	SP_EXPECT(!Thread::join_timeout(Thread::current(), 0));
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
