#include "lnc_window.h"
#include "lnc_net.h"
#include "lnc_package.h"
#include "lnc_text.h"
#include <snk/launcher/lnc_install_store.h>
#include <snk/launcher/lnc_release_list.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {
	constexpr char k_releases_url[] = "https://api.github.com/repos/Prorok1015/OpenGL_Engine/releases?per_page=100";
	constexpr wchar_t k_title[] = L"Snake Launcher";

	enum message : UINT { msg_progress = WM_APP + 1, msg_list, msg_installed };
	enum control : int { id_list = 100, id_notes, id_install, id_start, id_project, id_remove, id_refresh, id_progress, id_status };
	enum group : int { group_releases, group_candidates };

	struct row
	{
		std::string tag;
		lnc::release_version version;
		std::optional<lnc::release_entry> release;
		std::optional<lnc::installed_version> installed;

		bool prerelease() const { return version.candidate.has_value() || (release && release->prerelease); }
	};

	struct list_answer
	{
		lnc::release_list list;
		std::string json;
	};

	std::string read_file(const fs::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	std::string shown(const lnc::release_version& version)
	{
		return std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch);
	}

	class launcher_window
	{
	public:
		explicit launcher_window(fs::path root)
			: m_root(std::move(root))
			, m_store(m_root)
		{
		}

		LRESULT handle(HWND window, UINT message, WPARAM wide, LPARAM low);

	private:
		void create(HWND window);
		void layout();
		void dpi_changed();
		int px(int size) const { return MulDiv(size, static_cast<int>(m_dpi), 96); }

		HWND item(int id) const { return GetDlgItem(m_window, id); }
		void status(const std::string& text) const { SetWindowTextW(item(id_status), lnc::to_wide(text).c_str()); }
		bool ask(const std::string& text) const;
		void complain(const std::string& text) const;

		void rebuild();
		void selection_changed();
		const row* selected() const;

		void refresh();
		void list_arrived(std::unique_ptr<list_answer> answer);
		void install();
		void show_progress();
		void installed(std::unique_ptr<std::string> error);
		void remove();
		void start(const fs::path& project);
		void open_project();
		std::optional<fs::path> pick_project() const;
		bool project_may_open(const fs::path& project, const row& with) const;

		fs::path m_root;
		lnc::install_store m_store;
		HWND m_window = nullptr;
		HFONT m_font = nullptr;
		UINT m_dpi = 96;
		std::vector<lnc::release_entry> m_releases;
		std::vector<row> m_rows;

		std::atomic<const char*> m_stage{ "" };
		std::atomic<std::uint64_t> m_done{ 0 };
		std::atomic<std::uint64_t> m_total{ 0 };
		std::string m_installing;
		// Last: they stop and join before what they use goes away.
		std::jthread m_list_worker;
		std::jthread m_install_worker;
	};
}

bool launcher_window::ask(const std::string& text) const
{
	return MessageBoxW(m_window, lnc::to_wide(text).c_str(), k_title, MB_YESNO | MB_ICONQUESTION) == IDYES;
}

void launcher_window::complain(const std::string& text) const
{
	MessageBoxW(m_window, lnc::to_wide(text).c_str(), k_title, MB_OK | MB_ICONWARNING);
}

void launcher_window::create(HWND window)
{
	m_window = window;
	m_dpi = GetDpiForWindow(window);
	const auto add = [&](const wchar_t* kind, const wchar_t* text, DWORD style, int id, DWORD extended = 0) {
		CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
			GetModuleHandleW(nullptr), nullptr);
	};
	add(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, id_list, WS_EX_CLIENTEDGE);
	add(WC_EDITW, L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, id_notes, WS_EX_CLIENTEDGE);
	add(WC_BUTTONW, L"Install", WS_TABSTOP, id_install);
	add(WC_BUTTONW, L"Start", WS_TABSTOP, id_start);
	add(WC_BUTTONW, L"Open Project...", WS_TABSTOP, id_project);
	add(WC_BUTTONW, L"Remove", WS_TABSTOP, id_remove);
	add(WC_BUTTONW, L"Refresh", WS_TABSTOP, id_refresh);
	add(PROGRESS_CLASSW, L"", 0, id_progress);
	add(WC_STATICW, L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, id_status);

	const HWND list = item(id_list);
	ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
	const std::array<std::pair<const wchar_t*, int>, 3> columns{ { { L"Version", 150 }, { L"Status", 170 }, { L"Published", 110 } } };
	for (int i = 0; i < static_cast<int>(columns.size()); ++i) {
		LVCOLUMNW column{};
		column.mask = LVCF_TEXT | LVCF_WIDTH;
		column.pszText = const_cast<wchar_t*>(columns[static_cast<std::size_t>(i)].first);
		column.cx = px(columns[static_cast<std::size_t>(i)].second);
		ListView_InsertColumn(list, i, &column);
	}
	ListView_EnableGroupView(list, TRUE);
	const auto add_group = [&](int id, const wchar_t* name) {
		LVGROUP entry{};
		entry.cbSize = sizeof(entry);
		entry.mask = LVGF_HEADER | LVGF_GROUPID;
		entry.pszHeader = const_cast<wchar_t*>(name);
		entry.iGroupId = id;
		ListView_InsertGroup(list, -1, &entry);
	};
	add_group(group_releases, L"Releases");
	add_group(group_candidates, L"Candidates for testing (pre-releases)");

	dpi_changed();
	m_store.remove_leftovers();
	m_releases = lnc::parse_release_list(read_file(m_root / "releases.json")).releases;
	rebuild();
	refresh();
}

void launcher_window::dpi_changed()
{
	NONCLIENTMETRICSW metrics{};
	metrics.cbSize = sizeof(metrics);
	SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, m_dpi);
	const HFONT old = std::exchange(m_font, CreateFontIndirectW(&metrics.lfMessageFont));
	for (int id = id_list; id <= id_status; ++id) SendMessageW(item(id), WM_SETFONT, reinterpret_cast<WPARAM>(m_font), TRUE);
	if (old) DeleteObject(old);
	layout();
}

void launcher_window::layout()
{
	RECT area{};
	GetClientRect(m_window, &area);
	const int gap = px(10);
	const int button_height = px(28);
	const int button_width = px(120);
	const int line = px(20);
	const int width = std::max<int>(area.right - 2 * gap, 0);
	const int buttons_y = area.bottom - gap - line - gap - button_height;
	const int body = std::max(buttons_y - 2 * gap, 0);
	const int list_width = px(460);

	MoveWindow(item(id_list), gap, gap, std::min(list_width, width), body, TRUE);
	MoveWindow(item(id_notes), gap + list_width + gap, gap, std::max(width - list_width - gap, 0), body, TRUE);
	int x = gap;
	for (const int id : { id_install, id_start, id_project, id_remove, id_refresh }) {
		MoveWindow(item(id), x, buttons_y, button_width, button_height, TRUE);
		x += button_width + gap;
	}
	const int bar = px(200);
	MoveWindow(item(id_progress), gap, area.bottom - gap - line, bar, line, TRUE);
	MoveWindow(item(id_status), gap + bar + gap, area.bottom - gap - line, std::max(width - bar - gap, 0), line, TRUE);
}

void launcher_window::rebuild()
{
	const row* before = selected();
	const std::string kept = before ? before->tag : std::string{};

	m_rows.clear();
	for (const lnc::release_entry& release : m_releases) m_rows.push_back({ release.tag, release.version, release, std::nullopt });
	for (lnc::installed_version& version : m_store.installed()) {
		const auto known = std::ranges::find(m_rows, version.tag, &row::tag);
		if (known != m_rows.end()) {
			known->installed = std::move(version);
		} else {
			const std::string tag = version.tag;
			const lnc::release_version number = version.version;
			m_rows.push_back({ tag, number, std::nullopt, std::move(version) });
		}
	}
	std::ranges::sort(m_rows, [](const row& a, const row& b) { return a.version > b.version; });

	const HWND list = item(id_list);
	ListView_DeleteAllItems(list);
	int choose = 0;
	for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
		const row& entry = m_rows[static_cast<std::size_t>(i)];
		std::wstring name = lnc::to_wide(entry.tag);
		std::wstring state = entry.installed ? L"Installed" : L"Not installed";
		if (entry.prerelease()) state += L", pre-release";
		std::wstring date = entry.release ? lnc::to_wide(entry.release->published_at.substr(0, 10)) : std::wstring{};

		LVITEMW line{};
		line.mask = LVIF_TEXT | LVIF_GROUPID;
		line.iItem = i;
		line.iGroupId = entry.prerelease() ? group_candidates : group_releases;
		line.pszText = name.data();
		ListView_InsertItem(list, &line);
		ListView_SetItemText(list, i, 1, state.data());
		ListView_SetItemText(list, i, 2, date.data());
		if (entry.tag == kept) choose = i;
	}
	if (kept.empty()) {
		// A candidate is never what the launcher proposes.
		const auto release = std::ranges::find_if(m_rows, [](const row& entry) { return !entry.prerelease(); });
		if (release != m_rows.end()) choose = static_cast<int>(release - m_rows.begin());
	}
	if (!m_rows.empty()) ListView_SetItemState(list, choose, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
	selection_changed();
}

const row* launcher_window::selected() const
{
	const int index = ListView_GetNextItem(item(id_list), -1, LVNI_SELECTED);
	return index >= 0 && index < static_cast<int>(m_rows.size()) ? &m_rows[static_cast<std::size_t>(index)] : nullptr;
}

void launcher_window::selection_changed()
{
	const row* entry = selected();
	const bool busy = !m_installing.empty();
	const bool installed = entry && entry->installed;
	EnableWindow(item(id_install), busy || (entry && !installed && entry->release));
	SetWindowTextW(item(id_install), busy ? L"Cancel" : L"Install");
	EnableWindow(item(id_start), installed);
	EnableWindow(item(id_project), installed);
	EnableWindow(item(id_remove), installed && !busy);

	std::wstring notes;
	for (const wchar_t c : entry && entry->release ? lnc::to_wide(entry->release->notes) : std::wstring{}) {
		if (c == L'\r') continue;
		if (c == L'\n') notes += L'\r';
		notes += c;
	}
	SetWindowTextW(item(id_notes), notes.c_str());
}

void launcher_window::refresh()
{
	EnableWindow(item(id_refresh), FALSE);
	if (m_installing.empty()) status("Looking for versions...");
	m_list_worker = std::jthread([window = m_window](std::stop_token stop) {
		auto answer = std::make_unique<list_answer>();
		lnc::http_answer got = lnc::http_get(k_releases_url, stop);
		if (got.error.empty()) {
			answer->list = lnc::parse_release_list(got.body);
			answer->json = std::move(got.body);
		} else {
			answer->list.error = got.error;
		}
		if (PostMessageW(window, msg_list, 0, reinterpret_cast<LPARAM>(answer.get()))) (void)answer.release();
	});
}

void launcher_window::list_arrived(std::unique_ptr<list_answer> answer)
{
	EnableWindow(item(id_refresh), TRUE);
	if (!answer->list.error.empty()) {
		if (m_installing.empty()) status("The list is not up to date. " + answer->list.error);
		return;
	}
	m_releases = std::move(answer->list.releases);
	std::error_code error;
	fs::create_directories(m_root, error);
	std::ofstream(m_root / "releases.json", std::ios::binary | std::ios::trunc) << answer->json;
	rebuild();
	if (m_installing.empty()) status(m_releases.empty() ? "There are no releases yet" : "");
}

void launcher_window::install()
{
	if (!m_installing.empty()) {
		m_install_worker.request_stop();
		status("Cancelling...");
		return;
	}
	const row* entry = selected();
	if (!entry || !entry->release || entry->installed) return;

	m_installing = entry->tag;
	m_done = 0;
	m_total = 0;
	m_stage = "Preparing";
	show_progress();
	selection_changed();
	m_install_worker = std::jthread([this, window = m_window, release = *entry->release](std::stop_token stop) {
		std::uint64_t told = 0;
		const auto progress = [&](const lnc::install_progress& step) {
			m_stage = step.stage;
			m_done = step.done;
			m_total = step.total;
			// One message a megabyte, not one a packet.
			if (step.total == 0 || step.done == step.total || step.done - told >= 1'000'000) {
				told = step.done;
				PostMessageW(window, msg_progress, 0, 0);
			}
		};
		auto error = std::make_unique<std::string>(lnc::install_release(release, m_store, progress, stop));
		if (PostMessageW(window, msg_installed, 0, reinterpret_cast<LPARAM>(error.get()))) (void)error.release();
	});
}

void launcher_window::show_progress()
{
	if (m_installing.empty()) return;
	const std::uint64_t done = m_done;
	const std::uint64_t total = m_total;
	std::string text = std::string(m_stage.load()) + " " + m_installing;
	if (total != 0) text += ": " + std::to_string(done / 1'000'000) + " of " + std::to_string(total / 1'000'000) + " MB";
	if (!m_install_worker.get_stop_token().stop_requested()) status(text);

	const HWND bar = item(id_progress);
	const bool endless = total == 0;
	SetWindowLongPtrW(bar, GWL_STYLE, WS_CHILD | WS_VISIBLE | (endless ? PBS_MARQUEE : 0));
	SendMessageW(bar, PBM_SETMARQUEE, endless, 0);
	if (!endless) SendMessageW(bar, PBM_SETPOS, static_cast<WPARAM>(done * 100 / total), 0);
}

void launcher_window::installed(std::unique_ptr<std::string> error)
{
	const std::string tag = std::exchange(m_installing, {});
	const HWND bar = item(id_progress);
	SendMessageW(bar, PBM_SETMARQUEE, FALSE, 0);
	SetWindowLongPtrW(bar, GWL_STYLE, WS_CHILD | WS_VISIBLE);
	SendMessageW(bar, PBM_SETPOS, 0, 0);
	rebuild();
	status(error->empty() ? tag + " is installed" : tag + " is not installed. " + *error);
}

void launcher_window::remove()
{
	const row* entry = selected();
	if (!entry || !entry->installed || !m_installing.empty()) return;
	const std::string tag = entry->tag;
	if (!ask("Remove " + tag + " from this computer? Projects stay where they are.")) return;
	const HCURSOR before = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
	const std::string error = m_store.remove(tag);
	SetCursor(before);
	rebuild();
	status(error.empty() ? tag + " is removed" : error);
}

void launcher_window::start(const fs::path& project)
{
	const row* entry = selected();
	if (!entry || !entry->installed) return;
	if (const std::string error = lnc::start_editor(*entry->installed, project); !error.empty()) complain(error);
}

std::optional<fs::path> launcher_window::pick_project() const
{
	IFileOpenDialog* dialog = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return std::nullopt;
	std::optional<fs::path> out;
	const COMDLG_FILTERSPEC kinds[] = { { L"Snake project", L"*.snkproj" } };
	dialog->SetFileTypes(static_cast<UINT>(std::size(kinds)), kinds);
	IShellItem* chosen = nullptr;
	if (SUCCEEDED(dialog->Show(m_window)) && SUCCEEDED(dialog->GetResult(&chosen))) {
		PWSTR path = nullptr;
		if (SUCCEEDED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &path))) out = path;
		CoTaskMemFree(path);
		chosen->Release();
	}
	dialog->Release();
	return out;
}

bool launcher_window::project_may_open(const fs::path& project, const row& with) const
{
	const auto version = lnc::project_version(read_file(project));
	if (!version) {
		complain("This file does not say which engine version the project is for.");
		return false;
	}
	switch (lnc::compare_project(*version, with.version)) {
	case lnc::project_fit::same:
		return true;
	case lnc::project_fit::project_older:
		return ask("The project was made for engine " + shown(*version) + ", you chose " + with.tag
			+ ".\n\nIf you upgrade it there, the older version will not open it any more. Open it with " + with.tag + "?");
	case lnc::project_fit::project_newer:
		break;
	}
	const auto fitting = std::ranges::find_if(m_rows,
		[&](const row& entry) { return !entry.prerelease() && lnc::compare_project(*version, entry.version) == lnc::project_fit::same; });
	complain("The project was made for engine " + shown(*version) + ", and " + with.tag + " does not open it."
		+ (fitting == m_rows.end() ? std::string{} : "\n\nUse " + fitting->tag + "."));
	return false;
}

void launcher_window::open_project()
{
	const auto project = pick_project();
	const row* entry = selected();
	if (project && entry && entry->installed && project_may_open(*project, *entry)) start(*project);
}

LRESULT launcher_window::handle(HWND window, UINT message, WPARAM wide, LPARAM low)
{
	switch (message) {
	case WM_CREATE:
		create(window);
		return 0;
	case WM_SIZE:
		layout();
		return 0;
	case WM_GETMINMAXINFO:
		reinterpret_cast<MINMAXINFO*>(low)->ptMinTrackSize = { px(760), px(360) };
		return 0;
	case WM_DPICHANGED: {
		m_dpi = HIWORD(wide);
		const RECT& area = *reinterpret_cast<const RECT*>(low);
		SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOZORDER | SWP_NOACTIVATE);
		dpi_changed();
		return 0;
	}
	case WM_COMMAND:
		switch (LOWORD(wide)) {
		case id_install: install(); return 0;
		case id_start: start({}); return 0;
		case id_project: open_project(); return 0;
		case id_remove: remove(); return 0;
		case id_refresh: refresh(); return 0;
		default: break;
		}
		break;
	case WM_NOTIFY: {
		const NMHDR& note = *reinterpret_cast<const NMHDR*>(low);
		if (note.idFrom != id_list) break;
		if (note.code == LVN_ITEMCHANGED && (reinterpret_cast<const NMLISTVIEW*>(low)->uChanged & LVIF_STATE)) selection_changed();
		if (note.code == NM_DBLCLK) start({});
		return 0;
	}
	case msg_progress:
		show_progress();
		return 0;
	case msg_list:
		list_arrived(std::unique_ptr<list_answer>(reinterpret_cast<list_answer*>(low)));
		return 0;
	case msg_installed:
		installed(std::unique_ptr<std::string>(reinterpret_cast<std::string*>(low)));
		return 0;
	case WM_CLOSE:
		if (!m_installing.empty() && !ask("Stop installing " + m_installing + "?")) return 0;
		DestroyWindow(window);
		return 0;
	case WM_DESTROY:
		m_install_worker.request_stop();
		m_list_worker.request_stop();
		PostQuitMessage(0);
		return 0;
	default:
		break;
	}
	return DefWindowProcW(window, message, wide, low);
}

int lnc::run_window(HINSTANCE instance, int show, const fs::path& root)
{
	const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	const INITCOMMONCONTROLSEX controls{ sizeof(INITCOMMONCONTROLSEX), ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS };
	InitCommonControlsEx(&controls);

	launcher_window launcher(root);
	WNDCLASSEXW kind{};
	kind.cbSize = sizeof(kind);
	kind.hInstance = instance;
	kind.lpszClassName = k_window_class;
	kind.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	kind.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
	kind.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
	kind.lpfnWndProc = [](HWND window, UINT message, WPARAM wide, LPARAM low) -> LRESULT {
		if (message == WM_NCCREATE) {
			SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(low)->lpCreateParams));
		}
		auto* self = reinterpret_cast<launcher_window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
		return self ? self->handle(window, message, wide, low) : DefWindowProcW(window, message, wide, low);
	};
	RegisterClassExW(&kind);

	const int dpi = static_cast<int>(GetDpiForSystem());
	const HWND window = CreateWindowExW(0, k_window_class, k_title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
		MulDiv(960, dpi, 96), MulDiv(560, dpi, 96), nullptr, nullptr, instance, &launcher);
	if (!window) return 1;
	ShowWindow(window, show);

	MSG message{};
	while (GetMessageW(&message, nullptr, 0, 0) > 0) {
		if (IsDialogMessageW(window, &message)) continue;
		TranslateMessage(&message);
		DispatchMessageW(&message);
	}
	if (SUCCEEDED(com)) CoUninitialize();
	return static_cast<int>(message.wParam);
}
