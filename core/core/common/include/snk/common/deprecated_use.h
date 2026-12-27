#pragma once

// Around the engine's own uses of an API it still ships as [[deprecated]] (and the tests of that API): the warning is for
// the callers of the API, and the project's targets build with warnings as errors.
#if defined(_MSC_VER) && !defined(__clang__)
#define SNK_DEPRECATED_USE_BEGIN __pragma(warning(push)) __pragma(warning(disable : 4996))
#define SNK_DEPRECATED_USE_END __pragma(warning(pop))
#else
#define SNK_DEPRECATED_USE_BEGIN _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Wdeprecated-declarations\"")
#define SNK_DEPRECATED_USE_END _Pragma("GCC diagnostic pop")
#endif
