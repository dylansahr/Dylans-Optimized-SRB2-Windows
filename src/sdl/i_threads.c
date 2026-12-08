// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 2020-2023 by James R.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file  i_threads.c
/// \brief Multithreading abstraction

#include "../doomdef.h"
#include "../i_threads.h"

#include <SDL3/SDL.h>

typedef void * (*Create_fn)(void);

struct Link;
struct Thread;

typedef struct Link   * Link;
typedef struct Thread * Thread;

struct Link
{
	void * data;
	Link   next;
	Link   prev;
};

struct Thread
{
	I_thread_fn   entry;
	void        * userdata;

	SDL_Thread  * thread;
};

static Link    i_thread_pool;
static Link    i_mutex_pool;
static Link    i_cond_pool;

static I_mutex        i_thread_pool_mutex;
static I_mutex        i_mutex_pool_mutex;
static I_mutex        i_cond_pool_mutex;

static SDL_AtomicInt   i_threads_running = {1};

static I_mutex render_job_mutex;
static I_cond render_job_ready, render_job_done;
static I_render_job_fn render_job;
static void *render_job_data;
static INT32 render_job_next, render_job_count, render_job_remaining;

static Link
Insert_link (
		Link * head,
		Link   link
){
	link->prev = NULL;
	link->next = (*head);
	if ((*head))
		(*head)->prev = link;
	(*head)    = link;
	return link;
}

static void
Free_link (
		Link * head,
		Link   link
){
	if (link->prev)
		link->prev->next = link->next;
	else
		(*head) = link->next;

	if (link->next)
		link->next->prev = link->prev;

	free(link->data);
	free(link);
}

static Link
New_link (void *data)
{
	Link link;

	link = malloc(sizeof *link);

	if (! link)
		abort();

	link->data = data;

	return link;
}

static void *
Identity (
		Link      *  pool_anchor,
		I_mutex      pool_mutex,

		void      ** anchor,

		Create_fn    create_fn
){
	void * id;

	id = SDL_GetAtomicPointer(anchor);

	if (! id)
	{
		I_lock_mutex(&pool_mutex);
		{
			id = SDL_GetAtomicPointer(anchor);

			if (! id)
			{
				id = (*create_fn)();

				if (! id)
					abort();

				Insert_link(pool_anchor, New_link(id));

				SDL_SetAtomicPointer(anchor, id);
			}
		}
		I_unlock_mutex(pool_mutex);
	}

	return id;
}

static int
Worker (
		Link link
){
	Thread th;

	th = link->data;





	SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);

	(*th->entry)(th->userdata);

	if (SDL_GetAtomicInt(&i_threads_running))
	{
		I_lock_mutex(&i_thread_pool_mutex);
		{
			if (SDL_GetAtomicInt(&i_threads_running))
			{
				SDL_DetachThread(th->thread);
				Free_link(&i_thread_pool, link);
			}
		}
		I_unlock_mutex(i_thread_pool_mutex);
	}

	return 0;
}

void
I_spawn_thread (
		const char  * name,
		I_thread_fn   entry,
		void        * userdata
){
	Link   link;
	Thread th;

	th = malloc(sizeof *th);

	if (! th)
		abort();/* this is pretty GNU of me */

	th->entry    = entry;
	th->userdata = userdata;

	I_lock_mutex(&i_thread_pool_mutex);
	{
		link = Insert_link(&i_thread_pool, New_link(th));

		if (SDL_GetAtomicInt(&i_threads_running))
		{
			th->thread = SDL_CreateThread(
					(SDL_ThreadFunction)Worker,
					name,
					link
			);

			if (! th->thread)
				abort();
		}
	}
	I_unlock_mutex(i_thread_pool_mutex);
}

int
I_thread_is_stopped (void)
{
	return ( ! SDL_GetAtomicInt(&i_threads_running) );
}

void
I_start_threads (void)
{
	i_thread_pool_mutex = SDL_CreateMutex();
	i_mutex_pool_mutex  = SDL_CreateMutex();
	i_cond_pool_mutex   = SDL_CreateMutex();

	if (!(
				i_thread_pool_mutex &&
				i_mutex_pool_mutex  &&
				i_cond_pool_mutex
	)){
		abort();
	}
}

INT32 I_render_thread_count(void)
{
	return max(1, min(6, SDL_GetNumLogicalCPUCores()));
}

// The queue lock is held when this function is called and when it returns.
static void I_RunNextRenderJob(void)
{
	const INT32 job = render_job_next++;
	I_render_job_fn draw = render_job;
	void *data = render_job_data;
	I_unlock_mutex(render_job_mutex);

	draw(data, job);

	I_lock_mutex(&render_job_mutex);
	if (--render_job_remaining == 0)
		I_wake_one_cond(&render_job_done);
}

static void I_RenderWorker(void *unused)
{
	(void)unused;
	SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_NORMAL);
	I_lock_mutex(&render_job_mutex);
	for (;;)
	{
		while (render_job_next == render_job_count && !I_thread_is_stopped())
			I_hold_cond(&render_job_ready, render_job_mutex);
		if (I_thread_is_stopped())
			break;
		I_RunNextRenderJob();
	}
	I_unlock_mutex(render_job_mutex);
}

void I_run_render_jobs(I_render_job_fn draw, void *data, INT32 count)
{
	static boolean started;
	const INT32 threads = I_render_thread_count();
	if (count <= 1 || threads <= 1 || I_thread_is_stopped())
	{
		for (INT32 job = 0; job < count; ++job)
			draw(data, job);
		return;
	}

	I_lock_mutex(&render_job_mutex);
	if (!started)
	{
		for (INT32 worker = 1; worker < threads; ++worker)
			I_spawn_thread("Software renderer", I_RenderWorker, NULL);
		started = true;
	}

	render_job = draw;
	render_job_data = data;
	render_job_next = 0;
	render_job_count = render_job_remaining = count;
	I_wake_all_cond(&render_job_ready);

	while (render_job_next < render_job_count)
		I_RunNextRenderJob();
	while (render_job_remaining)
		I_hold_cond(&render_job_done, render_job_mutex);
	I_unlock_mutex(render_job_mutex);
}

void
I_stop_threads (void)
{
 Link link, next;
 Thread thread;
 if (!SDL_CompareAndSwapAtomicInt(&i_threads_running, 1, 0)) return;

 if (render_job_mutex)
 {
  I_lock_mutex(&render_job_mutex);
  I_wake_all_cond(&render_job_ready);
  I_unlock_mutex(render_job_mutex);
 }

 I_lock_mutex(&i_thread_pool_mutex);
 for (link = i_thread_pool; link; link = next)
 {
  next = link->next;
  thread = link->data;
  SDL_WaitThread(thread->thread, NULL);
  free(thread);
  free(link);
 }
 i_thread_pool = NULL;
 I_unlock_mutex(i_thread_pool_mutex);
}

void
I_release_thread_sync(void)
{
 Link link, next;
 if (SDL_GetAtomicInt(&i_threads_running) || !i_thread_pool_mutex) return;
 for (link = i_mutex_pool; link; link = next)
 {
  next = link->next;
  SDL_DestroyMutex(link->data);
  free(link);
 }
 for (link = i_cond_pool; link; link = next)
 {
  next = link->next;
  SDL_DestroyCondition(link->data);
  free(link);
 }
 SDL_DestroyMutex(i_thread_pool_mutex);
 SDL_DestroyMutex(i_mutex_pool_mutex);
 SDL_DestroyMutex(i_cond_pool_mutex);
 i_mutex_pool = i_cond_pool = NULL;
 i_thread_pool_mutex = i_mutex_pool_mutex = i_cond_pool_mutex = NULL;
}

void
I_lock_mutex (
		I_mutex * anchor
){
	SDL_Mutex * mutex;

	mutex = Identity(
			&i_mutex_pool,
			i_mutex_pool_mutex,
			anchor,
			(Create_fn)SDL_CreateMutex
	);

	if (!mutex)
		abort();
	SDL_LockMutex(mutex);
}

void
I_unlock_mutex (
		I_mutex id
){
	if (!id)
		abort();
	SDL_UnlockMutex(id);
}

void
I_hold_cond (
		I_cond  * cond_anchor,
		I_mutex   mutex_id
){
	SDL_Condition * cond;

	cond = Identity(
			&i_cond_pool,
			i_cond_pool_mutex,
			cond_anchor,
			(Create_fn)SDL_CreateCondition
	);

	if (!cond)
		abort();
	SDL_WaitCondition(cond, mutex_id);
}

void
I_wake_one_cond (
		I_cond * anchor
){
	SDL_Condition * cond;

	cond = Identity(
			&i_cond_pool,
			i_cond_pool_mutex,
			anchor,
			(Create_fn)SDL_CreateCondition
	);

	if (!cond)
		abort();
	SDL_SignalCondition(cond);
}

void
I_wake_all_cond (
		I_cond * anchor
){
	SDL_Condition * cond;

	cond = Identity(
			&i_cond_pool,
			i_cond_pool_mutex,
			anchor,
			(Create_fn)SDL_CreateCondition
	);

	if (!cond)
		abort();
	SDL_BroadcastCondition(cond);
}
