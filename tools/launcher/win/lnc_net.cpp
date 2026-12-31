#include "lnc_net.h"
#include "lnc_text.h"
#include <windows.h>
#include <winhttp.h>
#include <fstream>
#include <memory>
#include <vector>

namespace {
	struct close_handle
	{
		void operator()(void* handle) const { WinHttpCloseHandle(handle); }
	};
	using handle = std::unique_ptr<void, close_handle>;

	constexpr std::size_t k_answer_limit = 16u * 1024u * 1024u;

	struct request
	{
		handle session;
		handle connection;
		handle get;
		unsigned status = 0;
		std::string error;
	};

	std::string failed(const char* what)
	{
		return std::string(what) + ": " + lnc::error_text(GetLastError());
	}

	request open(const std::string& url)
	{
		request out;
		const std::wstring wide = lnc::to_wide(url);
		URL_COMPONENTS parts{};
		parts.dwStructSize = sizeof(parts);
		parts.dwHostNameLength = static_cast<DWORD>(-1);
		parts.dwUrlPathLength = static_cast<DWORD>(-1);
		parts.dwExtraInfoLength = static_cast<DWORD>(-1);
		if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) {
			out.error = "Not an https address: " + url;
			return out;
		}
		const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
		const std::wstring path(parts.lpszUrlPath);

		out.session.reset(WinHttpOpen(L"SnakeLauncher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
		if (out.session) WinHttpSetTimeouts(out.session.get(), 10'000, 10'000, 30'000, 30'000);
		if (out.session) out.connection.reset(WinHttpConnect(out.session.get(), host.c_str(), parts.nPort, 0));
		if (out.connection) {
			out.get.reset(WinHttpOpenRequest(out.connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
				WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
		}
		if (!out.get || !WinHttpSendRequest(out.get.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
			|| !WinHttpReceiveResponse(out.get.get(), nullptr)) {
			out.error = failed("No answer from the server");
			return out;
		}
		DWORD status = 0;
		DWORD size = sizeof(status);
		if (!WinHttpQueryHeaders(out.get.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
				&size, WINHTTP_NO_HEADER_INDEX)) {
			out.error = failed("No status in the answer");
		}
		out.status = status;
		return out;
	}

	// `take` returns false to stop.
	std::string read_all(const request& from, const std::function<bool(const char*, std::size_t)>& take, const std::stop_token& stop)
	{
		std::vector<char> buffer(256u * 1024u);
		for (;;) {
			if (stop.stop_requested()) return "Cancelled";
			DWORD got = 0;
			if (!WinHttpReadData(from.get.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &got)) return failed("The connection broke");
			if (got == 0) return {};
			if (!take(buffer.data(), got)) return "The answer cannot be stored";
		}
	}
}

lnc::http_answer lnc::http_get(const std::string& url, std::stop_token stop)
{
	http_answer out;
	const request get = open(url);
	out.status = get.status;
	out.error = get.error;
	if (!out.error.empty()) return out;
	out.error = read_all(get, [&](const char* data, std::size_t size) {
		out.body.append(data, size);
		return out.body.size() <= k_answer_limit;
	}, stop);
	return out;
}

std::string lnc::download(const std::string& url, const std::filesystem::path& file, std::uint64_t expected_size,
	const std::function<void(std::uint64_t done)>& progress, std::stop_token stop)
{
	const request get = open(url);
	if (!get.error.empty()) return get.error;
	if (get.status != HTTP_STATUS_OK) return "The server answered " + std::to_string(get.status);

	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	std::uint64_t done = 0;
	const std::string error = read_all(get, [&](const char* data, std::size_t size) {
		out.write(data, static_cast<std::streamsize>(size));
		done += size;
		progress(done);
		return out.good() && done <= expected_size;
	}, stop);
	if (!error.empty()) return error;
	out.close();
	if (!out) return "The download cannot be written to the disk";
	if (done != expected_size) return "The download was cut short";
	return {};
}
