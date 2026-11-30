// PROBE for #1559 (never merged): a res:// file is deleted while a live handle is held, then the resource system is destroyed.
// On a stack overflow (Windows) the handler prints the frames to stdout, because the CI log keeps stdout only.
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <array>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {

constexpr const char* MATERIAL = "res://res_teardown_probe/a.mat.desc";

constexpr const char* WORLD = R"({
	"__type": "world_desc", "__version": 5, "name": "w0", "systems": [],
	"children": [ { "__id": "00000000000000c2", "name": "Box" } ]
})";

constexpr const char* MODEL = R"({ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "res://res_teardown_probe/a.mat.desc" } } } ] })";

#ifdef _WIN32
LONG WINAPI report_stack_overflow(EXCEPTION_POINTERS* info)
{
	if (info->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) {
		return EXCEPTION_CONTINUE_SEARCH;
	}
#if defined(_M_X64)
	constexpr std::size_t k_walk = 400;
	constexpr std::size_t k_print = 40;
	const HANDLE process = GetCurrentProcess();
	const HANDLE thread = GetCurrentThread();
	CONTEXT context = *info->ContextRecord;
	STACKFRAME64 frame{};
	frame.AddrPC.Offset = context.Rip;
	frame.AddrPC.Mode = AddrModeFlat;
	frame.AddrFrame.Offset = context.Rbp;
	frame.AddrFrame.Mode = AddrModeFlat;
	frame.AddrStack.Offset = context.Rsp;
	frame.AddrStack.Mode = AddrModeFlat;

	std::array<DWORD64, k_walk> pcs{};
	std::size_t count = 0;
	while (count < k_walk && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr,
		SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
		pcs[count++] = frame.AddrPC.Offset;
	}

	alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
	SYMBOL_INFO* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
	const auto name_of = [&](DWORD64 pc) -> const char* {
		symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
		symbol->MaxNameLen = 255;
		DWORD64 displacement = 0;
		return SymFromAddr(process, pc, &displacement, symbol) ? symbol->Name : "?";
	};

	std::printf("PROBE STACK OVERFLOW: %zu frames walked\n", count);
	for (std::size_t i = 0; i < count && i < k_print; ++i) {
		std::printf("PROBE frame %zu: %s\n", i, name_of(pcs[i]));
	}

	std::array<DWORD64, k_walk> sorted = pcs;
	std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count));
	std::size_t best_run = 0;
	DWORD64 best_pc = 0;
	for (std::size_t i = 0; i < count;) {
		std::size_t j = i;
		while (j < count && sorted[j] == sorted[i]) {
			++j;
		}
		if (j - i > best_run) {
			best_run = j - i;
			best_pc = sorted[i];
		}
		i = j;
	}
	std::printf("PROBE most repeated frame: %s x%zu\n", name_of(best_pc), best_run);
#else
	std::printf("PROBE STACK OVERFLOW (no stack walk on this architecture)\n");
#endif
	std::fflush(stdout);
	TerminateProcess(GetCurrentProcess(), 3);
	return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void install_probe(const char* name)
{
#ifdef _WIN32
	static const bool installed = [] {
		SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
		SymInitialize(GetCurrentProcess(), nullptr, TRUE);
		AddVectoredExceptionHandler(1, report_stack_overflow);
		return true;
	}();
	(void)installed;
	ULONG guarantee = 128 * 1024;
	SetThreadStackGuarantee(&guarantee);
#endif
	std::printf("PROBE %s\n", name);
	std::fflush(stdout);
}

struct probe_file
{
	probe_file()
	{
		std::filesystem::create_directories(folder());
		std::ofstream(folder() / "a.mat.desc", std::ios::binary) << R"({ "__type": "material_desc" })";
	}

	~probe_file() { std::filesystem::remove_all(folder()); }

	void remove() const { std::filesystem::remove_all(folder()); }

	static std::filesystem::path folder() { return std::filesystem::absolute("./res/res_teardown_probe"); }
};

void spawn_instance(test_util::scene_env& env, entt::registry& registry, scn::world_desc& world)
{
	env.put("model.prefab.desc", MODEL);
	auto loaded = env.load<scn::world_desc>(env.put("w0.desc", WORLD));
	BOOST_REQUIRE(loaded);
	world = *loaded;

	scn::prefab_desc::prefab_node instance;
	instance.name = "Inst";
	instance.node_id = 0xc5;
	instance.components["inst"].type_name = "prefab_desc";
	instance.components["inst"].parent_desc = env.require_loaded<desc::desc_base>(test_util::scene_env::tag_of("model.prefab.desc"));
	world.get_root().children.push_back(instance);

	const entt::entity root = registry.create();
	scn::spawn_world(*env.assembler, registry, root, world, "w0", res::tag{});
	env.pump();
}

}

BOOST_AUTO_TEST_SUITE(ResTeardownProbe)

BOOST_AUTO_TEST_CASE(A_FileDeletedWhileAHandleIsHeld_ThenTheResourceSystemIsDestroyed)
{
	install_probe("A");
	probe_file file;
	{
		test_util::scene_env env;
		auto handle = env.require_loaded<desc::desc_base>(res::tag{ MATERIAL });
		BOOST_TEST(static_cast<bool>(handle.get_sync()));
		file.remove();
	}
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(B_TheSameThroughAnInstanceWhoseMeshUsesTheFile)
{
	install_probe("B");
	probe_file file;
	{
		test_util::scene_env env;
		scn::world_desc world;
		entt::registry registry;
		spawn_instance(env, registry, world);
		file.remove();
	}
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(C_AWithAChangeSignalForTheDeletedFile)
{
	install_probe("C");
	probe_file file;
	{
		test_util::scene_env env;
		auto handle = env.require_loaded<desc::desc_base>(res::tag{ MATERIAL });
		BOOST_TEST(static_cast<bool>(handle.get_sync()));
		file.remove();
		env.pump();
		env.rs->signal_changed(res::tag{ MATERIAL });
		env.pump();
	}
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(D_Control_TheFileGoesAfterTheResourceSystem)
{
	install_probe("D");
	probe_file file;
	{
		test_util::scene_env env;
		auto handle = env.require_loaded<desc::desc_base>(res::tag{ MATERIAL });
		BOOST_TEST(static_cast<bool>(handle.get_sync()));
	}
	file.remove();
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(E_Control_TheInstanceCaseWithTheFileGoingLast)
{
	install_probe("E");
	probe_file file;
	{
		test_util::scene_env env;
		scn::world_desc world;
		entt::registry registry;
		spawn_instance(env, registry, world);
	}
	file.remove();
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_SUITE_END()
