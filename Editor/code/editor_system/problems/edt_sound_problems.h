#pragma once
#include <snk/audio/aud_sound_resource.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace res { class resource_system; }

namespace edt
{
	// The sounds of the project as the problems of the source "audio" (#1976, EPIC-75 section 11): a `.sound.desc` that does not load, one
	// that keeps a long file whole in memory, and one with a damaged file, once an import or a playback found the damage: no file is
	// decoded for this. A missing sound card is no problem of the project and is not here. Main thread.
	//
	// A few sounds at a time are loaded and none is kept, so a project of long music does not stay in memory to say "no problems".
	class sound_problem_publisher
	{
	public:
		static constexpr const char* source = "audio";
		static constexpr std::size_t k_max_at_once = 4;
		static constexpr std::size_t k_max_rows = 200;

		using lister = std::function<std::vector<res::tag>()>;
		// What a file is now as a text that changes when its bytes do; empty: no such file.
		using stamper = std::function<std::string(const res::tag&)>;

		// Once a frame. When `revision` (of the asset database) moved, the sounds whose files changed are judged again, and those that did not
		// load. A sound keeps its rows until its new verdict is there.
		void follow(problem_list& problems, std::uint64_t revision, res::resource_system& resources, const lister& list, const stamper& stamp);
		// Told of any number of times; its rows go once the file changes.
		void file_is_damaged(const res::tag& file);
		// Drops the rows; the next follow() starts over.
		void clear(problem_list& problems);

		bool judging() const { return !m_judged_now.empty() || !m_waiting.empty(); }

	private:
		struct verdict
		{
			std::vector<problem> rows;
			std::vector<res::tag> clips;
			// The desc, its parent and the clips, and their stamps joined; empty: judged again at every revision.
			std::vector<res::tag> files;
			std::string stamp;
		};

		// One sound on its way to a verdict.
		struct judged
		{
			res::tag sound;
			res::res_handle<aud::sound_resource> handle;
		};

		static std::string stamp_of(const std::vector<res::tag>& files, const stamper& stamp);
		void relist(const lister& list, const stamper& stamp);
		// True once the sound has its verdict.
		bool judge(const judged& now, const stamper& stamp);
		bool is_damaged_now(const res::tag& file, const stamper& stamp);
		void publish(problem_list& problems, const stamper& stamp);

		std::uint64_t m_revision = ~std::uint64_t{ 0 };
		std::map<std::string, verdict, std::less<>> m_verdicts;
		std::vector<res::tag> m_waiting;
		std::vector<judged> m_judged_now;
		// By file: its stamp when the damage was told of; empty: there was none yet, the file is new.
		std::map<std::string, std::string, std::less<>> m_damaged;
		bool m_damage_told = false;
		std::vector<problem> m_rows;
	};
}
