/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Threads and their synchronisation, on pthreads. Every wait is measured on
 * the monotonic clock, and the main thread waits in short slices so that
 * Ctrl-C is noticed even when the signal lands on another thread.
 */

#include <common/sp_thread.h>

#include <pthread.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <common/sp_coll.h>
#include <common/sp_str.h>

/* Longest the main thread sleeps before it looks at the interrupt flag. */

#define INTERRUPT_SLICE 0.05

/**
 * @brief Point in time a wait gives up at.
 */

struct deadline {
	bool forever;
	double at; /**< Monotonic seconds. */
};

/**
 * @brief Lock without an owner: a flag guarded by a mutex.
 */

struct sp_lock {
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	bool locked;
};

/**
 * @brief Reentrant lock.
 */

struct sp_rlock {
	pthread_mutex_t mutex;
};

/**
 * @brief One thread blocked in sp_cond_wait(); lives on that thread's stack.
 */

struct waiter {
	struct waiter *next;
	bool notified;
};

/**
 * @brief Condition with its reentrant lock and the queue of its waiters.
 */

struct sp_cond {
	pthread_mutex_t mutex; /**< Recursive: the lock of the condition. */
	pthread_cond_t cv;
	pthread_t owner;
	int depth;             /**< Times the owner took the lock. */
	struct waiter *head;   /**< Waiters, oldest first. */
	struct waiter *tail;
};

/**
 * @brief Flag threads can wait for.
 */

struct sp_event {
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	bool flag;
};

/**
 * @brief Unbounded FIFO of pointers.
 */

struct sp_queue {
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	struct sp_vec *items;
	size_t head; /**< Index of the oldest item. */
};

/**
 * @brief A thread and what a join waits on.
 */

struct sp_thread {
	const char *name;
	bool daemon;
	sp_thread_target_fn target;
	void *ctx;
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	bool started;
	bool done;
};

static thread_local struct sp_thread *tls_current;
static thread_local int tls_is_main = -1;

static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sp_thread *main_thread;
static struct sp_vec *foreground; /* struct sp_thread: running, joined at exit */
static struct sp_vec *dummies;    /* struct sp_thread: keeps foreign threads' objects alive */
static int thread_counter;
static int dummy_counter;
static bool exit_hook_set;

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary origin.
 */

static double monotonic(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Tells whether the caller is the thread the process started with.
 *
 * @return true in the main thread.
 */

static bool on_main_thread(void)
{
	if (tls_is_main < 0)
		tls_is_main = syscall(SYS_gettid) == getpid();

	return tls_is_main == 1;
}

/**
 * @brief Turns a timeout into a deadline.
 *
 * @param timeout  Seconds, or SP_NO_TIMEOUT.
 * @return The deadline.
 */

static struct deadline deadline_in(double timeout)
{
	struct deadline dl;

	dl.forever = !(timeout < 1e18);
	dl.at = dl.forever ? 0 : monotonic() + (timeout > 0 ? timeout : 0);

	return dl;
}

/**
 * @brief Initialises a condition variable that measures on the monotonic clock.
 *
 * @param cv  Condition variable.
 */

static void cv_init(pthread_cond_t *cv)
{
	pthread_condattr_t attr;

	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(cv, &attr);
	pthread_condattr_destroy(&attr);
}

/**
 * @brief Initialises a recursive mutex.
 *
 * @param mutex  Mutex.
 */

static void recursive_init(pthread_mutex_t *mutex)
{
	pthread_mutexattr_t attr;

	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(mutex, &attr);
	pthread_mutexattr_destroy(&attr);
}

/**
 * @brief Waits on a condition variable until a monotonic time.
 *
 * @param cv     Condition variable.
 * @param mutex  Its mutex, held by the caller.
 * @param until  Monotonic seconds to give up at.
 */

static void cv_wait_until(pthread_cond_t *cv, pthread_mutex_t *mutex, double until)
{
	struct timespec ts;

	ts.tv_sec = (time_t)until;
	ts.tv_nsec = (long)((until - (double)ts.tv_sec) * 1e9);

	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}

	pthread_cond_timedwait(cv, mutex, &ts);
}

/**
 * @brief Makes one bounded wait; the caller loops on its own predicate.
 *
 * @param cv     Condition variable.
 * @param mutex  Its mutex, held by the caller.
 * @param dl     When to give up.
 * @return 0 to test the predicate again, 1 when the deadline has passed, -1
 *         with KeyboardInterrupt pending.
 */

static int wait_step(pthread_cond_t *cv, pthread_mutex_t *mutex, const struct deadline *dl)
{
	bool is_main = on_main_thread();
	double now = monotonic();
	double until;

	if (!dl->forever && now >= dl->at)
		return 1;

	if (dl->forever && !is_main) {
		pthread_cond_wait(cv, mutex);

		return 0;
	}

	until = dl->forever ? now + INTERRUPT_SLICE : dl->at;

	if (is_main && until > now + INTERRUPT_SLICE)
		until = now + INTERRUPT_SLICE;

	cv_wait_until(cv, mutex, until);

	if (is_main && sp_check_interrupt() < 0)
		return -1;

	return 0;
}

/**
 * @brief Creates an unlocked lock: threading.Lock().
 *
 * The lock has no owner: any thread may release it.
 *
 * @return The lock.
 */

struct sp_lock *sp_lock_new(void)
{
	struct sp_lock *lock = SP_NEW(struct sp_lock);

	pthread_mutex_init(&lock->mutex, NULL);
	cv_init(&lock->cv);

	return lock;
}

/**
 * @brief Takes the lock, waiting as long as needed.
 *
 * Never fails and is not interrupted by Ctrl-C: critical sections are short.
 *
 * @param lock  Lock.
 */

void sp_lock_acquire(struct sp_lock *lock)
{
	pthread_mutex_lock(&lock->mutex);

	while (lock->locked)
		pthread_cond_wait(&lock->cv, &lock->mutex);

	lock->locked = true;
	pthread_mutex_unlock(&lock->mutex);
}

/**
 * @brief Takes the lock unless it stays held for the whole timeout.
 *
 * A timeout of 0 is acquire(blocking=False).
 *
 * @param lock     Lock.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the lock was taken.
 */

bool sp_lock_acquire_timeout(struct sp_lock *lock, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	bool taken;

	pthread_mutex_lock(&lock->mutex);

	while (lock->locked) {
		if (dl.forever) {
			pthread_cond_wait(&lock->cv, &lock->mutex);
		} else {
			if (monotonic() >= dl.at)
				break;

			cv_wait_until(&lock->cv, &lock->mutex, dl.at);
		}
	}

	taken = !lock->locked;
	lock->locked = true;
	pthread_mutex_unlock(&lock->mutex);

	return taken;
}

/**
 * @brief Releases the lock.
 *
 * @param lock  Lock.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "release unlocked lock" when it is not held.
 */

int sp_lock_release(struct sp_lock *lock)
{
	bool held;

	pthread_mutex_lock(&lock->mutex);
	held = lock->locked;
	lock->locked = false;
	pthread_cond_signal(&lock->cv);
	pthread_mutex_unlock(&lock->mutex);

	if (!held)
		return SP_RAISE_INT(&RuntimeError, "release unlocked lock");

	return 0;
}

/**
 * @brief Tells whether the lock is held by anyone.
 *
 * @param lock  Lock.
 * @return true when it is held.
 */

bool sp_lock_locked(struct sp_lock *lock)
{
	bool held;

	pthread_mutex_lock(&lock->mutex);
	held = lock->locked;
	pthread_mutex_unlock(&lock->mutex);

	return held;
}

/**
 * @brief Creates a reentrant lock: threading.RLock().
 *
 * @return The lock.
 */

struct sp_rlock *sp_rlock_new(void)
{
	struct sp_rlock *lock = SP_NEW(struct sp_rlock);

	recursive_init(&lock->mutex);

	return lock;
}

/**
 * @brief Takes the reentrant lock; its owner may take it again.
 *
 * @param lock  Lock.
 */

void sp_rlock_acquire(struct sp_rlock *lock)
{
	pthread_mutex_lock(&lock->mutex);
}

/**
 * @brief Undoes one sp_rlock_acquire().
 *
 * @param lock  Lock.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot release un-acquired lock" when the calling
 *            thread does not own it.
 */

int sp_rlock_release(struct sp_rlock *lock)
{
	if (pthread_mutex_unlock(&lock->mutex) != 0)
		return SP_RAISE_INT(&RuntimeError, "cannot release un-acquired lock");

	return 0;
}

/**
 * @brief Creates a condition with its own reentrant lock: threading.Condition().
 *
 * @return The condition.
 */

struct sp_cond *sp_cond_new(void)
{
	struct sp_cond *cond = SP_NEW(struct sp_cond);

	recursive_init(&cond->mutex);
	cv_init(&cond->cv);

	return cond;
}

/**
 * @brief Tells whether the calling thread holds the lock of a condition.
 *
 * @param cond  Condition.
 * @return true when the caller owns the lock.
 */

static bool cond_owned(const struct sp_cond *cond)
{
	return cond->depth > 0 && pthread_equal(cond->owner, pthread_self());
}

/**
 * @brief Takes the lock of the condition (entering `with cond:`).
 *
 * @param cond  Condition.
 */

void sp_cond_acquire(struct sp_cond *cond)
{
	pthread_mutex_lock(&cond->mutex);
	cond->owner = pthread_self();
	cond->depth++;
}

/**
 * @brief Releases the lock of the condition (leaving `with cond:`).
 *
 * @param cond  Condition.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot release un-acquired lock".
 */

int sp_cond_release(struct sp_cond *cond)
{
	if (!cond_owned(cond))
		return SP_RAISE_INT(&RuntimeError, "cannot release un-acquired lock");

	cond->depth--;
	pthread_mutex_unlock(&cond->mutex);

	return 0;
}

/**
 * @brief Waits to be notified: cond.wait(timeout).
 *
 * The lock is released while waiting, however many times it was taken, and
 * held again when the call returns, whatever the outcome. There is no
 * spurious wake-up: true means a notification was received.
 *
 * @param cond     Condition, locked by the caller.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when notified; false on timeout or with a pending error.
 * @exception RuntimeError "cannot wait on un-acquired lock".
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_cond_wait(struct sp_cond *cond, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	struct waiter self = { NULL, false };
	struct waiter **link;
	int depth;
	int rc = 0;
	int i;

	if (!cond_owned(cond)) {
		sp_raise(&RuntimeError, "cannot wait on un-acquired lock");

		return false;
	}

	if (cond->tail)
		cond->tail->next = &self;
	else
		cond->head = &self;

	cond->tail = &self;

	/*
	 * The wait itself drops the last level of the lock; the depth is zeroed
	 * so that whoever takes the lock meanwhile counts from a clean state.
	 */

	depth = cond->depth;
	cond->depth = 0;

	for (i = 1; i < depth; i++)
		pthread_mutex_unlock(&cond->mutex);

	while (!self.notified) {
		rc = wait_step(&cond->cv, &cond->mutex, &dl);

		if (rc)
			break;
	}

	if (!self.notified) {
		struct waiter *previous = NULL;

		for (link = &cond->head; *link != &self; link = &(*link)->next)
			previous = *link;

		*link = self.next;

		if (cond->tail == &self)
			cond->tail = previous;
	}

	for (i = 1; i < depth; i++)
		pthread_mutex_lock(&cond->mutex);

	cond->owner = pthread_self();
	cond->depth = depth;

	return rc < 0 ? false : self.notified;
}

/**
 * @brief Wakes up to n waiting threads: cond.notify(n).
 *
 * @param cond  Condition, locked by the caller.
 * @param n     Number of waiters to wake.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot notify on un-acquired lock".
 */

int sp_cond_notify(struct sp_cond *cond, size_t n)
{
	if (!cond_owned(cond))
		return SP_RAISE_INT(&RuntimeError, "cannot notify on un-acquired lock");

	while (n-- > 0 && cond->head) {
		struct waiter *woken = cond->head;

		cond->head = woken->next;

		if (!cond->head)
			cond->tail = NULL;

		woken->notified = true;
	}

	pthread_cond_broadcast(&cond->cv);

	return 0;
}

/**
 * @brief Wakes every waiting thread: cond.notify_all().
 *
 * @param cond  Condition, locked by the caller.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "cannot notify on un-acquired lock".
 */

int sp_cond_notify_all(struct sp_cond *cond)
{
	return sp_cond_notify(cond, (size_t)-1);
}

/**
 * @brief Creates a cleared event: threading.Event().
 *
 * @return The event.
 */

struct sp_event *sp_event_new(void)
{
	struct sp_event *event = SP_NEW(struct sp_event);

	pthread_mutex_init(&event->mutex, NULL);
	cv_init(&event->cv);

	return event;
}

/**
 * @brief Sets the flag and wakes every thread waiting for it.
 *
 * @param event  Event.
 */

void sp_event_set(struct sp_event *event)
{
	pthread_mutex_lock(&event->mutex);
	event->flag = true;
	pthread_cond_broadcast(&event->cv);
	pthread_mutex_unlock(&event->mutex);
}

/**
 * @brief Clears the flag.
 *
 * @param event  Event.
 */

void sp_event_clear(struct sp_event *event)
{
	pthread_mutex_lock(&event->mutex);
	event->flag = false;
	pthread_mutex_unlock(&event->mutex);
}

/**
 * @brief Reads the flag.
 *
 * @param event  Event.
 * @return true when the event is set.
 */

bool sp_event_is_set(struct sp_event *event)
{
	bool flag;

	pthread_mutex_lock(&event->mutex);
	flag = event->flag;
	pthread_mutex_unlock(&event->mutex);

	return flag;
}

/**
 * @brief Waits until the flag is set: event.wait(timeout).
 *
 * @param event    Event.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the flag is set; false on timeout or with a pending error.
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_event_wait(struct sp_event *event, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	bool flag;
	int rc = 0;

	pthread_mutex_lock(&event->mutex);

	while (!event->flag) {
		rc = wait_step(&event->cv, &event->mutex, &dl);

		if (rc)
			break;
	}

	flag = event->flag;
	pthread_mutex_unlock(&event->mutex);

	return rc < 0 ? false : flag;
}

/**
 * @brief Creates an unbounded FIFO queue: queue.Queue().
 *
 * @return The queue.
 */

struct sp_queue *sp_queue_new(void)
{
	struct sp_queue *queue = SP_NEW(struct sp_queue);

	pthread_mutex_init(&queue->mutex, NULL);
	cv_init(&queue->cv);
	queue->items = sp_vec_new();

	return queue;
}

/**
 * @brief Appends an item; NULL is an item like any other.
 *
 * @param queue  Queue.
 * @param item   Item.
 */

void sp_queue_put(struct sp_queue *queue, void *item)
{
	pthread_mutex_lock(&queue->mutex);
	sp_vec_push(queue->items, item);
	pthread_cond_signal(&queue->cv);
	pthread_mutex_unlock(&queue->mutex);
}

/**
 * @brief Removes the oldest item, waiting for one: queue.get(timeout=timeout).
 *
 * A false return without a pending error is the queue staying empty for the
 * whole timeout (queue.Empty). A timeout of 0 is get_nowait().
 *
 * @param queue    Queue.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @param item     Receives the item; may be NULL.
 * @return true when an item was removed.
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_queue_get(struct sp_queue *queue, double timeout, void **item)
{
	struct deadline dl = deadline_in(timeout);
	struct sp_vec *items = queue->items;
	bool found;
	int rc = 0;

	pthread_mutex_lock(&queue->mutex);

	while (queue->head >= items->len) {
		rc = wait_step(&queue->cv, &queue->mutex, &dl);

		if (rc)
			break;
	}

	found = rc >= 0 && queue->head < items->len;

	if (found) {
		if (item)
			*item = items->items[queue->head];

		items->items[queue->head++] = NULL;

		if (queue->head == items->len) {
			sp_vec_clear(items);
			queue->head = 0;
		} else if (queue->head >= 256 && queue->head * 2 >= items->len) {
			memmove(items->items, items->items + queue->head,
				(items->len - queue->head) * sizeof(items->items[0]));
			items->len -= queue->head;
			queue->head = 0;
		}
	}

	pthread_mutex_unlock(&queue->mutex);

	return found;
}

/**
 * @brief Number of items waiting: queue.qsize().
 *
 * @param queue  Queue.
 * @return The number of items.
 */

size_t sp_queue_len(struct sp_queue *queue)
{
	size_t len;

	pthread_mutex_lock(&queue->mutex);
	len = queue->items->len - queue->head;
	pthread_mutex_unlock(&queue->mutex);

	return len;
}

/**
 * @brief Allocates a thread object.
 *
 * @param name    Name of the thread.
 * @param daemon  Daemon flag.
 * @return The thread object, not started.
 */

static struct sp_thread *thread_alloc(const char *name, bool daemon)
{
	struct sp_thread *thread = SP_NEW(struct sp_thread);

	thread->name = name;
	thread->daemon = daemon;
	pthread_mutex_init(&thread->mutex, NULL);
	cv_init(&thread->cv);

	return thread;
}

/**
 * @brief Waits for a thread to end.
 *
 * @param thread  Thread.
 * @param dl      When to give up.
 * @return 1 when the thread has ended, 0 when the deadline passed first, -1
 *         with KeyboardInterrupt pending.
 */

static int thread_wait(struct sp_thread *thread, const struct deadline *dl)
{
	bool done;
	int rc = 0;

	pthread_mutex_lock(&thread->mutex);

	while (!thread->done) {
		rc = wait_step(&thread->cv, &thread->mutex, dl);

		if (rc)
			break;
	}

	done = thread->done;
	pthread_mutex_unlock(&thread->mutex);

	if (rc < 0)
		return -1;

	return done ? 1 : 0;
}

/**
 * @brief At exit, waits for the threads that are not daemons.
 *
 * Ctrl-C abandons the wait and lets the process exit.
 */

static void join_foreground(void)
{
	struct deadline forever = { true, 0 };
	struct sp_thread *self = tls_current;

	for (;;) {
		struct sp_thread *pending = NULL;
		size_t i;

		pthread_mutex_lock(&registry_lock);

		for (i = 0; foreground && i < foreground->len && !pending; i++) {
			if (foreground->items[i] != self)
				pending = static_cast<sp_thread*>(foreground->items[i]);
		}

		pthread_mutex_unlock(&registry_lock);

		if (!pending)
			return;

		if (thread_wait(pending, &forever) < 0) {
			sp_err_clear();

			return;
		}
	}
}

/**
 * @brief Entry point of every thread started by sp_thread_start().
 *
 * @param arg  The struct sp_thread.
 * @return NULL.
 */

static void *thread_main(void *arg)
{
	struct sp_thread *thread = static_cast<sp_thread*>(arg);
	ssize_t index;

	tls_current = thread;
	thread->target(thread->ctx);

	if (sp_err()) {
		if (!sp_err_is(&SystemExit))
			fprintf(stderr, "Exception in thread %s:\n%s\n", thread->name, sp_err_format());

		sp_err_clear();
	}

	/* Out of the registry first: the exit hook waits on `done` of what it finds there. */

	if (!thread->daemon) {
		pthread_mutex_lock(&registry_lock);
		index = sp_vec_index(foreground, thread);

		if (index >= 0)
			sp_vec_pop(foreground, index);

		pthread_mutex_unlock(&registry_lock);
	}

	pthread_mutex_lock(&thread->mutex);
	thread->done = true;
	pthread_cond_broadcast(&thread->cv);
	pthread_mutex_unlock(&thread->mutex);

	return NULL;
}

/**
 * @brief Describes a thread without starting it: threading.Thread(...).
 *
 * @param target  Body of the thread.
 * @param ctx     Passed to target.
 * @param name    Name of the thread; NULL gives "Thread-N".
 * @param daemon  true for a thread the process does not wait for when it
 *                exits; a thread that is not a daemon is joined at exit.
 * @return The thread.
 */

struct sp_thread *sp_thread_new(sp_thread_target_fn target, void *ctx, const char *name,
				bool daemon)
{
	struct sp_thread *thread;

	if (!name) {
		pthread_mutex_lock(&registry_lock);
		name = sp_fmt("Thread-%d", ++thread_counter);
		pthread_mutex_unlock(&registry_lock);
	}

	thread = thread_alloc(sp_strdup(name), daemon);
	thread->target = target;
	thread->ctx = ctx;

	return thread;
}

/**
 * @brief Starts the thread.
 *
 * @param thread  Thread.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError "threads can only be started once", or
 *            "can't start new thread" when the system refuses.
 */

int sp_thread_start(struct sp_thread *thread)
{
	unsigned long handle;
	bool again;

	pthread_mutex_lock(&thread->mutex);
	again = thread->started;
	thread->started = true;
	pthread_mutex_unlock(&thread->mutex);

	if (again)
		return SP_RAISE_INT(&RuntimeError, "threads can only be started once");

	if (!thread->daemon) {
		pthread_mutex_lock(&registry_lock);

		if (!foreground)
			foreground = sp_vec_new();

		sp_vec_push(foreground, thread);

		if (!exit_hook_set) {
			exit_hook_set = true;
			atexit(join_foreground);
		}

		pthread_mutex_unlock(&registry_lock);
	}

	if (sp_thread_create(&handle, thread_main, thread) != 0) {
		ssize_t index;

		if (!thread->daemon) {
			pthread_mutex_lock(&registry_lock);
			index = sp_vec_index(foreground, thread);

			if (index >= 0)
				sp_vec_pop(foreground, index);

			pthread_mutex_unlock(&registry_lock);
		}

		pthread_mutex_lock(&thread->mutex);
		thread->done = true;
		pthread_mutex_unlock(&thread->mutex);

		return SP_RAISE_INT(&RuntimeError, "can't start new thread");
	}

	sp_thread_detach(handle);

	return 0;
}

/**
 * @brief Creates and starts a thread in one call.
 *
 * @param target  Body of the thread.
 * @param ctx     Passed to target.
 * @param name    Name of the thread; NULL gives "Thread-N".
 * @param daemon  As sp_thread_new().
 * @return The running thread; NULL with a pending error.
 * @exception RuntimeError "can't start new thread".
 */

struct sp_thread *sp_thread_spawn(sp_thread_target_fn target, void *ctx, const char *name,
				  bool daemon)
{
	struct sp_thread *thread = sp_thread_new(target, ctx, name, daemon);

	if (sp_thread_start(thread) < 0)
		return NULL;

	return thread;
}

/**
 * @brief Waits for the thread to end: thread.join(timeout).
 *
 * Named so because sp_thread_join() is the low-level join of sp_core.h. Pass
 * SP_NO_TIMEOUT for a plain join().
 *
 * @param thread   Thread.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the thread has ended, which is `not thread.is_alive()`
 *         after the join; false on timeout or with a pending error.
 * @exception RuntimeError "cannot join thread before it is started" or
 *            "cannot join current thread".
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_thread_join_timeout(struct sp_thread *thread, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	bool started;

	pthread_mutex_lock(&thread->mutex);
	started = thread->started;
	pthread_mutex_unlock(&thread->mutex);

	if (!started) {
		sp_raise(&RuntimeError, "cannot join thread before it is started");

		return false;
	}

	if (thread == sp_thread_current()) {
		sp_raise(&RuntimeError, "cannot join current thread");

		return false;
	}

	return thread_wait(thread, &dl) == 1;
}

/**
 * @brief Tells whether the thread is running.
 *
 * @param thread  Thread.
 * @return true from sp_thread_start() until its body returns.
 */

bool sp_thread_is_alive(struct sp_thread *thread)
{
	bool alive;

	pthread_mutex_lock(&thread->mutex);
	alive = thread->started && !thread->done;
	pthread_mutex_unlock(&thread->mutex);

	return alive;
}

/**
 * @brief Name of the thread.
 *
 * @param thread  Thread.
 * @return Its name.
 */

const char *sp_thread_name(const struct sp_thread *thread)
{
	return thread->name;
}

/**
 * @brief Tells whether the thread is a daemon.
 *
 * @param thread  Thread.
 * @return The daemon flag given at creation.
 */

bool sp_thread_daemon(const struct sp_thread *thread)
{
	return thread->daemon;
}

/**
 * @brief The calling thread: threading.current_thread().
 *
 * Compare the result by pointer. The main thread is named "MainThread"; a
 * thread that was not created by this module gets an object named "Dummy-N".
 *
 * @return The thread object of the caller, never NULL.
 */

struct sp_thread *sp_thread_current(void)
{
	struct sp_thread *thread;

	if (tls_current)
		return tls_current;

	pthread_mutex_lock(&registry_lock);

	if (on_main_thread()) {
		if (!main_thread) {
			main_thread = thread_alloc("MainThread", false);
			main_thread->started = true;
		}

		thread = main_thread;
	} else {
		thread = thread_alloc(sp_fmt("Dummy-%d", ++dummy_counter), true);
		thread->started = true;

		if (!dummies)
			dummies = sp_vec_new();

		sp_vec_push(dummies, thread);
	}

	pthread_mutex_unlock(&registry_lock);
	tls_current = thread;

	return thread;
}
