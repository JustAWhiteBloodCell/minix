// The C++ program of the cmake suite: four threads call a function of the
// shared library, and zlib (found with find_package) compresses a buffer.
#include <pthread.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>

extern "C" int square(int);

static int results[4];

static void *
work(void *arg)
{
	long i = reinterpret_cast<long>(arg);

	results[i] = square(static_cast<int>(i) + 2);
	return nullptr;
}

int
main()
{
	pthread_t t[4];
	unsigned char in[1000], out[1100];
	uLongf outlen = sizeof(out);

	for (long i = 0; i < 4; i++)
		if (pthread_create(&t[i], nullptr, work, reinterpret_cast<void *>(i)) != 0)
			return 1;
	for (auto &thread : t)
		pthread_join(thread, nullptr);
	std::memset(in, 'a', sizeof(in));
	if (compress(out, &outlen, in, sizeof(in)) != Z_OK)
		return 1;
	std::printf("squares %d %d %d %d, zlib %lu bytes\n", results[0],
	    results[1], results[2], results[3], static_cast<unsigned long>(outlen));
	return results[0] == 4 && results[3] == 25 ? 0 : 1;
}
