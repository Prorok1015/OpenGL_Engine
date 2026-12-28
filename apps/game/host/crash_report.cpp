#include "crash_report.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <elf.h>
#include <execinfo.h>
#include <link.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace
{
	using snk::game_host::detail::raw_writer;

	constexpr int k_max_frames = 48;

	class line
	{
	public:
		line& text(std::string_view more)
		{
			const std::size_t size = std::min(more.size(), m_text.size() - m_size);
			std::memcpy(m_text.data() + m_size, more.data(), size);
			m_size += size;
			return *this;
		}

		line& number(std::uint64_t value, unsigned base, int digits = 1)
		{
			std::array<char, 24> reversed{};
			int size = 0;
			for (; value != 0 || size < digits; value /= base) reversed[size++] = "0123456789ABCDEF"[value % base];
			while (size > 0) text({ &reversed[--size], 1 });
			return *this;
		}

		line& hex(std::uint64_t value, int digits = 1) { return number(value, 16, digits); }

		void write(raw_writer writer)
		{
			text("\n");
			m_text[m_size - 1] = '\n';
			writer(m_text.data(), m_size);
		}

		template<std::size_t Size>
		void copy_to(std::array<char, Size>& out) const
		{
			const std::size_t size = std::min(m_size, Size - 1);
			std::memcpy(out.data(), m_text.data(), size);
			out[size] = '\0';
		}

	private:
		std::array<char, 400> m_text{};
		std::size_t m_size = 0;
	};

	struct module_file
	{
		std::uintptr_t base = 0;
		std::array<char, 128> name{};
		std::array<char, 80> symbols{};
	};

	unsigned long s_main_thread = 0;

#ifdef _WIN32
	using query_thread_fn = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
	query_thread_fn s_query_thread = nullptr;
	// Its GetThreadDescription asks the heap for the text, this one writes into ours.
	constexpr int k_thread_name_information = 38;

	unsigned long thread_id() { return GetCurrentThreadId(); }

	template<std::size_t Size>
	void to_utf8(const wchar_t* text, int length, std::array<char, Size>& out)
	{
		const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), static_cast<int>(Size) - 1, nullptr, nullptr);
		out[static_cast<std::size_t>(std::max(size, 0))] = '\0';
	}

	void thread_name(std::array<char, 128>& out)
	{
		struct
		{
			USHORT length;
			USHORT maximum;
			wchar_t* buffer;
			std::array<wchar_t, 64> text;
		} name{};
		ULONG size = 0;
		if (!s_query_thread || s_query_thread(GetCurrentThread(), k_thread_name_information, &name, sizeof(name), &size) != 0) return;
		if (name.buffer) to_utf8(name.buffer, std::min<int>(name.length / sizeof(wchar_t), 40), out);
	}

	int walk_stack(void** frames) { return CaptureStackBackTrace(1, k_max_frames, frames, nullptr); }

	void read_symbol_id(const char* base, std::array<char, 80>& out)
	{
		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
		const IMAGE_DATA_DIRECTORY& directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
		const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + directory.VirtualAddress);
		for (std::size_t i = 0; i < directory.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i) {
			struct code_view
			{
				DWORD signature;
				GUID id;
				DWORD age;
			};
			if (entries[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || entries[i].SizeOfData < sizeof(code_view) || entries[i].AddressOfRawData == 0) continue;
			code_view view{};
			std::memcpy(&view, base + entries[i].AddressOfRawData, sizeof(view));
			constexpr DWORD k_rsds = 0x53445352;
			if (view.signature != k_rsds) continue;
			line id;
			id.text("pdb ").hex(view.id.Data1, 8).hex(view.id.Data2, 4).hex(view.id.Data3, 4);
			for (const unsigned char byte : view.id.Data4) id.hex(byte, 2);
			id.hex(view.age);
			id.copy_to(out);
			return;
		}
	}

	bool find_module(std::uintptr_t address, module_file& out)
	{
		HMODULE module = nullptr;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(address), &module)) {
			return false;
		}
		out.base = reinterpret_cast<std::uintptr_t>(module);
		static std::array<wchar_t, 1024> path;
		const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
		const std::wstring_view whole(path.data(), length);
		const std::wstring_view name = whole.substr(whole.find_last_of(L"\\/") + 1);
		to_utf8(name.data(), static_cast<int>(std::min<std::size_t>(name.size(), 40)), out.name);
		read_symbol_id(reinterpret_cast<const char*>(module), out.symbols);
		return true;
	}
#else
	std::array<char, 128> s_program{};

	unsigned long thread_id() { return static_cast<unsigned long>(::syscall(SYS_gettid)); }
	void thread_name(std::array<char, 128>& out) { ::prctl(PR_GET_NAME, out.data()); }
	int walk_stack(void** frames) { return ::backtrace(frames, k_max_frames); }

	std::string_view file_name(std::string_view path) { return path.substr(path.find_last_of('/') + 1); }

	void read_symbol_id(const char* notes, std::size_t size, std::array<char, 80>& out)
	{
		const auto aligned = [](std::size_t value) { return (value + 3) & ~std::size_t{ 3 }; };
		while (size > sizeof(ElfW(Nhdr))) {
			ElfW(Nhdr) note{};
			std::memcpy(&note, notes, sizeof(note));
			const std::size_t whole = sizeof(note) + aligned(note.n_namesz) + aligned(note.n_descsz);
			if (whole > size) return;
			const char* name = notes + sizeof(note);
			if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0) {
				line id;
				id.text("build id ");
				for (std::size_t i = 0; i < std::min<std::size_t>(note.n_descsz, 32); ++i) id.hex(static_cast<unsigned char>(name[4 + i]), 2);
				id.copy_to(out);
				return;
			}
			notes += whole;
			size -= whole;
		}
	}

	struct module_search
	{
		std::uintptr_t address;
		module_file* out;
	};

	int look_at_module(dl_phdr_info* info, std::size_t, void* data)
	{
		const auto& search = *static_cast<module_search*>(data);
		const auto segments = [info](auto&& visit) {
			for (int i = 0; i < info->dlpi_phnum; ++i) visit(info->dlpi_phdr[i], info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
		};
		bool holds = false;
		segments([&](const ElfW(Phdr) & segment, std::uintptr_t start) {
			holds = holds || (segment.p_type == PT_LOAD && search.address >= start && search.address - start < segment.p_memsz);
		});
		if (!holds) return 0;
		search.out->base = info->dlpi_addr;
		const std::string_view path = info->dlpi_name ? info->dlpi_name : "";
		const std::string_view name = path.empty() ? std::string_view(s_program.data()) : file_name(path);
		std::memcpy(search.out->name.data(), name.data(), std::min(name.size(), search.out->name.size() - 1));
		segments([&](const ElfW(Phdr) & segment, std::uintptr_t start) {
			if (segment.p_type == PT_NOTE && search.out->symbols[0] == '\0') {
				read_symbol_id(reinterpret_cast<const char*>(start), segment.p_memsz, search.out->symbols);
			}
		});
		return 1;
	}

	bool find_module(std::uintptr_t address, module_file& out)
	{
		module_search search{ address, &out };
		return ::dl_iterate_phdr(&look_at_module, &search) == 1;
	}
#endif
}

void snk::game_host::detail::prepare_crash_report()
{
	s_main_thread = thread_id();
#ifdef _WIN32
	if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
		s_query_thread = reinterpret_cast<query_thread_fn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryInformationThread")));
	}
#else
	std::array<char, 1024> path{};
	const ssize_t size = ::readlink("/proc/self/exe", path.data(), path.size() - 1);
	const std::string_view name = file_name({ path.data(), static_cast<std::size_t>(std::max<ssize_t>(size, 0)) });
	std::memcpy(s_program.data(), name.data(), std::min(name.size(), s_program.size() - 1));
	// The first call loads libgcc, which asks for memory.
	std::array<void*, 2> frames{};
	::backtrace(frames.data(), static_cast<int>(frames.size()));
#endif
}

void snk::game_host::detail::write_crash_thread(raw_writer write)
{
	std::array<char, 128> name{};
	const unsigned long id = thread_id();
	if (id != s_main_thread) thread_name(name);
	line().text("thread: '").text(id == s_main_thread ? "main" : name.data()).text("' (id ").number(id, 10).text(")").write(write);
}

void snk::game_host::detail::write_crash_stack(raw_writer write)
{
	std::array<void*, k_max_frames> frames{};
	const int depth = walk_stack(frames.data());
	// Not on the stack, which may be nearly spent; only the first thread to die reports.
	static std::array<module_file, 16> modules;
	std::size_t known = 0;
	line().text("stack:").write(write);
	for (int i = 0; i < depth; ++i) {
		// A return address: one byte back lies in the call.
		const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(frames[i]) - 1;
		module_file module;
		if (!find_module(address, module)) {
			line().text("  0x").hex(address).write(write);
			continue;
		}
		line().text("  ").text(module.name.data()).text("+0x").hex(address - module.base).write(write);
		const auto last = modules.begin() + known;
		if (known < modules.size() && std::none_of(modules.begin(), last, [&](const module_file& one) { return one.base == module.base; })) {
			modules[known++] = module;
		}
	}
	line().text("symbols:").write(write);
	for (std::size_t i = 0; i < known; ++i) {
		line().text("  ").text(modules[i].name.data()).text(" ").text(modules[i].symbols[0] ? modules[i].symbols.data() : "no id").write(write);
	}
}
