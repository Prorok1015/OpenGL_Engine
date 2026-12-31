#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>

namespace lnc
{
	struct http_answer
	{
		std::string body;
		// Empty when the server answered, whatever it said.
		std::string error;
		unsigned status = 0;
	};

	// GitHub's "List releases" of the engine, without a login.
	inline constexpr char k_releases_url[] = "https://api.github.com/repos/Prorok1015/OpenGL_Engine/releases?per_page=100";

	// HTTPS only, through the system's proxy.
	http_answer http_get(const std::string& url, std::stop_token stop);

	// Empty on success. A file cut short is an error: `expected_size` is what the release says.
	std::string download(const std::string& url, const std::filesystem::path& file, std::uint64_t expected_size,
		const std::function<void(std::uint64_t done)>& progress, std::stop_token stop);
}
