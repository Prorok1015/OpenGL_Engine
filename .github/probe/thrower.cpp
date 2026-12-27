#include <stdexcept>
extern "C" __declspec(dllexport) __declspec(noinline) void throw_in_dll() { throw std::runtime_error("from the dll"); }
