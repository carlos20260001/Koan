/*
 * Copyright 2015, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


#include "Worker.h"


static const bigtime_t kWorkerTimeout = 1000000;
	// One second until a worker thread quits without a job

static const int32 kWorkerCountPerCPU = 3;

static int32 sWorkerCount;
	// running workers, the main worker included
static int32 sMaxWorkerCount = kWorkerCountPerCPU;


/*!	A worker about to run a job adds another one while queued jobs
	outnumber the workers, up to the maximum. Every worker does it, not only
	the main one: a job may block its worker for long (a service's start),
	and the others quit after a second without work.
*/
static void
add_worker_if_needed(JobQueue& queue)
{
	int32 count = atomic_get(&sWorkerCount);
	size_t jobCount = queue.CountJobs();
	if (jobCount > INT_MAX)
		jobCount = INT_MAX;
	if ((int32)jobCount > count && count < atomic_get(&sMaxWorkerCount)) {
		Worker* worker = new Worker(queue);
		if (worker->Init() != B_OK)
			delete worker;
	}
}


Worker::Worker(JobQueue& queue)
	:
	fThread(-1),
	fJobQueue(queue)
{
}


Worker::~Worker()
{
}


status_t
Worker::Init()
{
	fThread = spawn_thread(&Worker::_Process, Name(), B_NORMAL_PRIORITY,
		this);
	if (fThread < 0)
		return fThread;

	status_t status = resume_thread(fThread);
	if (status == B_OK)
		atomic_add(&sWorkerCount, 1);

	return status;
}


status_t
Worker::Process()
{
	while (true) {
		BJob* job;
		status_t status = fJobQueue.Pop(Timeout(), false, &job);
		if (status != B_OK)
			return status;

		add_worker_if_needed(fJobQueue);
		status = Run(job);
		if (status != B_OK) {
			// TODO: proper error reporting on failed job!
			debug_printf("Launching %s failed: %s\n", job->Title().String(),
				strerror(status));
		}
	}
}


bigtime_t
Worker::Timeout() const
{
	return kWorkerTimeout;
}


const char*
Worker::Name() const
{
	return "worker";
}


status_t
Worker::Run(BJob* job)
{
	return job->Run();
}


/*static*/ status_t
Worker::_Process(void* _self)
{
	Worker* self = (Worker*)_self;
	status_t status = self->Process();
	atomic_add(&sWorkerCount, -1);
	delete self;

	return status;
}


// #pragma mark -


MainWorker::MainWorker(JobQueue& queue)
	:
	Worker(queue)
{
	// TODO: keep track of workers, and quit them on destruction
	system_info info;
	if (get_system_info(&info) == B_OK)
		atomic_set(&sMaxWorkerCount, info.cpu_count * kWorkerCountPerCPU);
}


void
MainWorker::SetMaxWorkerCount(int32 count)
{
	if (count > 0)
		atomic_set(&sMaxWorkerCount, count);
}


bigtime_t
MainWorker::Timeout() const
{
	return B_INFINITE_TIMEOUT;
}


const char*
MainWorker::Name() const
{
	return "main worker";
}


status_t
MainWorker::Run(BJob* job)
{
	return Worker::Run(job);
}
