/*
 * Check the thread support of libc++ and libcxxrt: std::thread, std::mutex,
 * std::condition_variable, std::async, std::call_once, thread_local,
 * std::shared_timed_mutex, the guard of static local variables, and
 * exceptions in threads. libc++ must be built with thread support: else
 * this program does not compile.
 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <future>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <vector>

static int failures;

static void check(const char *title, bool ok)
{
	std::printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static bool threads_run()
{
	std::atomic<int> count(0);
	std::vector<std::thread> threads;

	for (int i = 0; i < 4; i++)
		threads.emplace_back([&count] { count++; });
	for (auto &t : threads)
		t.join();
	return count == 4;
}

static bool ids_differ()
{
	std::thread::id other;
	std::thread t([&other] { other = std::this_thread::get_id(); });

	t.join();
	return other != std::this_thread::get_id() && other != std::thread::id();
}

static bool mutex_counts()
{
	std::mutex m;
	long counter = 0;
	std::vector<std::thread> threads;

	for (int i = 0; i < 4; i++)
		threads.emplace_back([&] {
			for (int j = 0; j < 20000; j++) {
				std::lock_guard<std::mutex> lock(m);
				counter++;
			}
		});
	for (auto &t : threads)
		t.join();
	return counter == 80000;
}

static bool condition_wakes()
{
	std::mutex m;
	std::condition_variable cv;
	bool ready = false;
	std::thread t([&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		std::lock_guard<std::mutex> lock(m);
		ready = true;
		cv.notify_one();
	});
	std::unique_lock<std::mutex> lock(m);
	bool ok = cv.wait_for(lock, std::chrono::seconds(5),
	    [&] { return ready; });

	lock.unlock();
	t.join();
	return ok;
}

static bool condition_times_out()
{
	std::mutex m;
	std::condition_variable cv;
	std::unique_lock<std::mutex> lock(m);
	auto start = std::chrono::steady_clock::now();
	auto status = cv.wait_for(lock, std::chrono::milliseconds(200));
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
	    std::chrono::steady_clock::now() - start).count();

	return status == std::cv_status::timeout && ms >= 150 && ms < 2000;
}

static bool async_gives_value()
{
	auto f = std::async(std::launch::async, [] { return 42; });

	return f.get() == 42;
}

static bool exception_crosses_future()
{
	auto f = std::async(std::launch::async,
	    []() -> int { throw std::runtime_error("x"); });

	try {
		f.get();
	} catch (const std::runtime_error &) {
		return true;
	}
	return false;
}

static bool once_runs_once()
{
	std::once_flag flag;
	std::atomic<int> calls(0);
	std::vector<std::thread> threads;

	for (int i = 0; i < 4; i++)
		threads.emplace_back([&] {
			std::call_once(flag, [&] { calls++; });
		});
	for (auto &t : threads)
		t.join();
	return calls == 1;
}

static std::atomic<int> destroyed(0);

struct Local {
	int value = 7;
	~Local() { destroyed++; }
};

static thread_local Local local;

static bool thread_local_works()
{
	int seen = 0;
	std::thread t([&seen] { local.value = 9; seen = local.value; });

	t.join();
	return seen == 9 && local.value == 7 && destroyed == 1;
}

static std::atomic<int> constructed(0);

struct Slow {
	Slow()
	{
		constructed++;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
};

static bool static_guard()
{
	std::vector<std::thread> threads;

	for (int i = 0; i < 4; i++)
		threads.emplace_back([] { static Slow slow; (void)slow; });
	for (auto &t : threads)
		t.join();
	return constructed == 1;
}

static bool shared_lock_works()
{
	std::shared_timed_mutex m;
	std::atomic<int> readers(0), most(0);
	std::vector<std::thread> threads;

	for (int i = 0; i < 3; i++)
		threads.emplace_back([&] {
			std::shared_lock<std::shared_timed_mutex> lock(m);
			int n = ++readers;
			for (int old = most; n > old &&
			    !most.compare_exchange_weak(old, n);)
				;
			std::this_thread::sleep_for(
			    std::chrono::milliseconds(100));
			readers--;
		});
	for (auto &t : threads)
		t.join();
	std::unique_lock<std::shared_timed_mutex> lock(m);
	return most > 1;
}

int main()
{
	check("std::thread runs and joins", threads_run());
	check("each thread has its own id", ids_differ());
	check("std::mutex protects a counter", mutex_counts());
	check("std::condition_variable wakes a waiter", condition_wakes());
	check("std::condition_variable::wait_for times out",
	    condition_times_out());
	check("std::async gives the value", async_gives_value());
	check("an exception goes through std::future",
	    exception_crosses_future());
	check("std::call_once calls once", once_runs_once());
	check("thread_local is per thread and is destroyed",
	    thread_local_works());
	check("a static local variable is constructed once", static_guard());
	check("std::shared_lock lets readers share the lock",
	    shared_lock_works());
	if (failures == 0)
		std::printf("ALL PASSED\n");
	return failures != 0;
}
