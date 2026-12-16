/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Threads and their synchronisation: locks, reentrant locks, conditions,
 * events, a FIFO queue and thread objects that can be joined with a timeout.
 *
 * Timeouts are seconds. SP_NO_TIMEOUT waits without limit; a value of zero
 * or less does not wait at all. A wait made by the main thread notices
 * Ctrl-C: it then returns false with KeyboardInterrupt pending, so test
 * sp_err() where the main thread may wait for long. Other threads are never
 * interrupted.
 *
 * Objects are collected like everything else; nothing is destroyed by hand.
 */

#ifndef SP_THREAD_H
#define SP_THREAD_H

#include <pthread.h>

#include <common/sp_core.h>
#include <common/sp_coll.h>

class Cond;
class Event;
class Lock;
class Queue;
class Rlock;
class Thread;

/**
 * @brief Body of a thread.
 *
 * An error left pending when it returns is reported on stderr and dropped.
 *
 * @param ctx  Context given to Thread::create().
 */

typedef void (*sp_thread_target_fn)(void *ctx);

#ifndef SP_NO_TIMEOUT
#define SP_NO_TIMEOUT (__builtin_inf())
#endif

/**
 * @brief Lock without an owner: a flag guarded by a mutex.
 */

class Lock {
public:
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	bool locked;

	/**
	 * @brief Creates an unlocked lock: threading.Lock().
	 *
	 * The lock has no owner: any thread may release it.
	 *
	 * @return The lock.
	 */

	static Lock *create();

	/**
	 * @brief Takes the lock, waiting as long as needed.
	 *
	 * Never fails and is not interrupted by Ctrl-C: critical sections are short.
	 *
	 * @param lock  Lock.
	 */

	static void acquire(Lock *lock);

	/**
	 * @brief Takes the lock unless it stays held for the whole timeout.
	 *
	 * A timeout of 0 is acquire(blocking=False).
	 *
	 * @param lock     Lock.
	 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
	 * @return true when the lock was taken.
	 */

	static bool acquire_timeout(Lock *lock, double timeout);

	/**
	 * @brief Releases the lock.
	 *
	 * @param lock  Lock.
	 * @return 0, or -1 with a pending error.
	 * @exception RuntimeError "release unlocked lock" when it is not held.
	 */

	static int release(Lock *lock);

	/**
	 * @brief Tells whether the lock is held by anyone.
	 *
	 * @param lock  Lock.
	 * @return true when it is held.
	 */

	static bool get_locked(Lock *lock);
};

/**
 * @brief Reentrant lock.
 */

class Rlock {
public:
	pthread_mutex_t mutex;

	/**
	 * @brief Creates a reentrant lock: threading.RLock().
	 *
	 * @return The lock.
	 */

	static Rlock *create();

	/**
	 * @brief Takes the reentrant lock; its owner may take it again.
	 *
	 * @param lock  Lock.
	 */

	static void acquire(Rlock *lock);

	/**
	 * @brief Undoes one Rlock::acquire().
	 *
	 * @param lock  Lock.
	 * @return 0, or -1 with a pending error.
	 * @exception RuntimeError "cannot release un-acquired lock" when the calling
	 *            thread does not own it.
	 */

	static int release(Rlock *lock);
};

/**
 * @brief Condition with its reentrant lock and the queue of its waiters.
 */

class Cond {
public:
	pthread_mutex_t mutex; /**< Recursive: the lock of the condition. */
	pthread_cond_t cv;
	pthread_t owner;
	int depth;             /**< Times the owner took the lock. */
	struct waiter *head;   /**< Waiters, oldest first. */
	struct waiter *tail;

	/**
	 * @brief Creates a condition with its own reentrant lock: threading.Condition().
	 *
	 * @return The condition.
	 */

	static Cond *create();

	/**
	 * @brief Takes the lock of the condition (entering `with cond:`).
	 *
	 * @param cond  Condition.
	 */

	static void acquire(Cond *cond);

	/**
	 * @brief Releases the lock of the condition (leaving `with cond:`).
	 *
	 * @param cond  Condition.
	 * @return 0, or -1 with a pending error.
	 * @exception RuntimeError "cannot release un-acquired lock".
	 */

	static int release(Cond *cond);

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

	static bool wait(Cond *cond, double timeout);

	/**
	 * @brief Wakes up to n waiting threads: cond.notify(n).
	 *
	 * @param cond  Condition, locked by the caller.
	 * @param n     Number of waiters to wake.
	 * @return 0, or -1 with a pending error.
	 * @exception RuntimeError "cannot notify on un-acquired lock".
	 */

	static int notify(Cond *cond, size_t n);

	/**
	 * @brief Wakes every waiting thread: cond.notify_all().
	 *
	 * @return 0, or -1 with a pending error.
	 * @exception RuntimeError "cannot notify on un-acquired lock".
	 */

	int notify_all();
};

/**
 * @brief Flag threads can wait for.
 */

class Event {
public:
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	bool flag;

	/**
	 * @brief Creates a cleared event: threading.Event().
	 *
	 * @return The event.
	 */

	static Event *create();

	/**
	 * @brief Sets the flag and wakes every thread waiting for it.
	 *
	 * @param event  Event.
	 */

	static void set(Event *event);

	/**
	 * @brief Clears the flag.
	 *
	 * @param event  Event.
	 */

	static void clear(Event *event);

	/**
	 * @brief Reads the flag.
	 *
	 * @param event  Event.
	 * @return true when the event is set.
	 */

	static bool is_set(Event *event);

	/**
	 * @brief Waits until the flag is set: event.wait(timeout).
	 *
	 * @param event    Event.
	 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
	 * @return true when the flag is set; false on timeout or with a pending error.
	 * @exception KeyboardInterrupt in the main thread.
	 */

	static bool wait(Event *event, double timeout);
};

/**
 * @brief Unbounded FIFO of pointers.
 */

class Queue {
public:
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	Vec *items;
	size_t head; /**< Index of the oldest item. */

	/**
	 * @brief Creates an unbounded FIFO queue: queue.Queue().
	 *
	 * @return The queue.
	 */

	static Queue *create();

	/**
	 * @brief Appends an item; NULL is an item like any other.
	 *
	 * @param queue  Queue.
	 * @param item   Item.
	 */

	static void put(Queue *queue, void *item);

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

	static bool get(Queue *queue, double timeout, void **item);

	/**
	 * @brief Number of items waiting: queue.qsize().
	 *
	 * @param queue  Queue.
	 * @return The number of items.
	 */

	static size_t len(Queue *queue);
};

/**
 * @brief A thread and what a join waits on.
 */

class Thread {
public:
	const char *name;
	bool daemon;
	sp_thread_target_fn target;
	void *ctx;
	pthread_mutex_t mutex;
	pthread_cond_t cv;
	bool started;
	bool done;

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

	static Thread *create(sp_thread_target_fn target, void *ctx, const char *name,
					bool daemon);

	/**
	 * @brief Starts the thread.
	 *
	 * @param thread  Thread.
	 * @return 0, or -1 with a pending error.
	 * @exception RuntimeError "threads can only be started once", or
	 *            "can't start new thread" when the system refuses.
	 */

	static int start(Thread *thread);

	/**
	 * @brief Creates and starts a thread in one call.
	 *
	 * @param target  Body of the thread.
	 * @param ctx     Passed to target.
	 * @param name    Name of the thread; NULL gives "Thread-N".
	 * @param daemon  As Thread::create().
	 * @return The running thread; NULL with a pending error.
	 * @exception RuntimeError "can't start new thread".
	 */

	static Thread *spawn(sp_thread_target_fn target, void *ctx, const char *name,
				       bool daemon);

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

	static bool join_timeout(Thread *thread, double timeout);

	/**
	 * @brief Tells whether the thread is running.
	 *
	 * @param thread  Thread.
	 * @return true from Thread::start() until its body returns.
	 */

	static bool is_alive(Thread *thread);

	/**
	 * @brief Name of the thread.
	 *
	 * @return Its name.
	 */

	const char *get_name() const;

	/**
	 * @brief Tells whether the thread is a daemon.
	 *
	 * @return The daemon flag given at creation.
	 */

	bool get_daemon() const;

	/**
	 * @brief The calling thread: threading.current_thread().
	 *
	 * Compare the result by pointer. The main thread is named "MainThread"; a
	 * thread that was not created by this module gets an object named "Dummy-N".
	 *
	 * @return The thread object of the caller, never NULL.
	 */

	static Thread *current();
};

#endif
