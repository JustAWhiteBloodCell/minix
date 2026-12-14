/*
 * Check __cxa_thread_atexit(3) of libc. The compiler registers the
 * destructor of a C++ thread_local object with it. The destructor must run
 * when its thread ends, also for the main thread at exit(3), before the
 * destructors of static objects. If libc does not have
 * __cxa_thread_atexit, this program does not link.
 */
#include <cstdio>
#include <cstdlib>
#include <pthread.h>

static int destroyed;		/* thread_local destructors that ran */
static int order_ok = 1;	/* main thread: thread_local before static */
static bool statics_gone;

struct Counted {
	int value = 1;
	~Counted()
	{
		destroyed++;
		if (statics_gone)
			order_ok = 0;
	}
};

struct Static {
	~Static()
	{
		statics_gone = true;
		/* destroyed: 2 threads and the main thread */
		bool ok = destroyed == 3 && order_ok;
		std::printf("%s  thread_local of main() goes at exit(3), "
		    "before static objects\n", ok ? "PASS" : "FAIL");
		if (!ok)
			_Exit(1);
	}
};

static Static static_object;
static thread_local Counted counted;

static void *thread_main(void *exit_explicitly)
{
	counted.value = 2;
	if (exit_explicitly != nullptr)
		pthread_exit(nullptr);
	return nullptr;
}

int main()
{
	pthread_t t;

	counted.value = 3;
	pthread_create(&t, nullptr, thread_main, nullptr);
	pthread_join(t, nullptr);
	std::printf("%s  thread_local goes when the thread returns\n",
	    destroyed == 1 ? "PASS" : "FAIL");

	pthread_create(&t, nullptr, thread_main, &t);
	pthread_join(t, nullptr);
	std::printf("%s  thread_local goes at pthread_exit(3)\n",
	    destroyed == 2 ? "PASS" : "FAIL");

	(void)static_object;
	return destroyed == 2 ? 0 : 1;
}
