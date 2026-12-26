#include <windows.h>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
namespace fs = std::filesystem;
template <class F> void attempt(const char* what, F&& f)
{
	try {
		const std::string out = f();
		std::printf("  %-34s ok  ", what);
		for (unsigned char c : out) std::printf("%02X ", c);
		std::printf("\n");
	} catch (const std::exception& e) {
		std::printf("  %-34s THROWS %s\n", what, e.what());
	}
}
int main()
{
	std::printf("ACP %u\n", GetACP());
	const auto s = [](const char8_t* t) { return std::string(reinterpret_cast<const char*>(t)); };
	const std::pair<const char*, const char8_t*> names[] = {
		{ "Igra (D0 98)", u8"levels/Игра.desc" }, { "Arena (D0 90)", u8"levels/Арена.desc" }, { "level (no gap)", u8"levels/уровень.desc" },
		{ "e-acute", u8"levels/é.desc" }, { "japanese", u8"levels/日本.desc" } };
	for (const auto& [label, text] : names) {
		std::printf("%s\n", label);
		attempt("path(utf8).stem().string()", [&] { return fs::path(s(text)).stem().string(); });
		attempt("path(u8).string()", [&] { return fs::path(text).string(); });
	}
}
