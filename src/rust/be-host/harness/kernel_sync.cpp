/*
 * Semaphores, find_thread() and libroot's user-space mutex for the fake
 * kernel, so libbe's BLocker and app_server's locks run on the build host.
 * Semaphores count as the kernel's do; acquiring waits (with
 * B_RELATIVE_TIMEOUT, up to the timeout).
 *
 * Distributed under the terms of the MIT License.
 */

#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>

#include <OS.h>

#include <locks.h>


namespace {

struct Semaphore {
	int32						count;
	bool						deleted;
};

std::mutex sLock;
std::condition_variable sChanged;
std::map<sem_id, Semaphore> sSems;
sem_id sNextSem = 1;

}	// namespace


extern "C" {

sem_id
create_sem(int32 count, const char* name)
{
	std::lock_guard<std::mutex> lock(sLock);
	sem_id id = sNextSem++;
	sSems[id] = Semaphore{count, false};
	return id;
}

status_t
delete_sem(sem_id id)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sSems.find(id);
	if (it == sSems.end())
		return B_BAD_SEM_ID;
	sSems.erase(it);
	sChanged.notify_all();
	return B_OK;
}

status_t
acquire_sem_etc(sem_id id, int32 count, uint32 flags, bigtime_t timeout)
{
	std::unique_lock<std::mutex> lock(sLock);
	bool timed = (flags & (B_RELATIVE_TIMEOUT | B_ABSOLUTE_TIMEOUT)) != 0;
	auto deadline = std::chrono::steady_clock::now()
		+ std::chrono::microseconds(timed && timeout > 0
			? std::min<bigtime_t>(timeout, 3600LL * 1000000) : 0);
	while (true) {
		auto it = sSems.find(id);
		if (it == sSems.end())
			return B_BAD_SEM_ID;
		if (it->second.count >= count) {
			it->second.count -= count;
			return B_OK;
		}
		if (!timed)
			sChanged.wait(lock);
		else if (timeout <= 0)
			return B_WOULD_BLOCK;
		else if (sChanged.wait_until(lock, deadline)
				== std::cv_status::timeout) {
			it = sSems.find(id);
			if (it == sSems.end())
				return B_BAD_SEM_ID;
			if (it->second.count < count)
				return B_TIMED_OUT;
		}
	}
}

status_t
acquire_sem(sem_id id)
{
	return acquire_sem_etc(id, 1, 0, 0);
}

status_t
release_sem_etc(sem_id id, int32 count, uint32 flags)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sSems.find(id);
	if (it == sSems.end())
		return B_BAD_SEM_ID;
	it->second.count += count;
	sChanged.notify_all();
	return B_OK;
}

status_t
release_sem(sem_id id)
{
	return release_sem_etc(id, 1, 0);
}

status_t
get_sem_count(sem_id id, int32* _count)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sSems.find(id);
	if (it == sSems.end())
		return B_BAD_SEM_ID;
	*_count = it->second.count;
	return B_OK;
}

/*!	find_thread(NULL): this thread's id (the Linux thread id). By name it
	finds nothing.
*/
thread_id
find_thread(const char* name)
{
	if (name != NULL)
		return B_NAME_NOT_FOUND;
	return (thread_id)syscall(SYS_gettid);
}


// libroot's user-space mutex (locks.h): its `lock` word, 0 when free,
// taken by compare-and-swap; waiters yield.

void
__mutex_init(mutex* lock, const char* name)
{
	lock->name = name;
	lock->lock = 0;
	lock->flags = 0;
}

void
__mutex_init_etc(mutex* lock, const char* name, uint32 flags)
{
	__mutex_init(lock, name);
	lock->flags = flags;
}

void __mutex_destroy(mutex* lock) {}

status_t
__mutex_lock(mutex* lock)
{
	std::atomic_ref<int32> word(lock->lock);
	int32 expected = 0;
	while (!word.compare_exchange_weak(expected, 1,
			std::memory_order_acquire)) {
		expected = 0;
		sched_yield();
	}
	return B_OK;
}

void
__mutex_unlock(mutex* lock)
{
	std::atomic_ref<int32>(lock->lock).store(0, std::memory_order_release);
}

}	// extern "C"


extern "C" {

bigtime_t
system_time()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

/*!	No threads are spawned through the fake kernel. */
status_t
wait_for_thread(thread_id thread, status_t* _returnValue)
{
	return B_BAD_THREAD_ID;
}

void
debug_printf(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
}

}	// extern "C"


extern "C" status_t
_get_thread_info(thread_id id, thread_info* info, size_t size)
{
	// Every thread belongs to the one team the test process plays.
	memset(info, 0, size);
	info->thread = id;
	info->team = 1;
	return B_OK;
}
