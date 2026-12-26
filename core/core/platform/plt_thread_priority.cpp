#include <snk/platform/plt_thread_priority.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

bool plt::raise_thread_priority() noexcept
{
#if defined(_WIN32)
	return ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL) != 0;
#elif defined(__APPLE__)
	return ::pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0) == 0;
#elif defined(__linux__)
	// The nice value is of the thread on Linux. Most users may not lower it.
	constexpr int k_nice = -5;
	return ::setpriority(PRIO_PROCESS, static_cast<id_t>(::syscall(SYS_gettid)), k_nice) == 0;
#else
	return false;
#endif
}
