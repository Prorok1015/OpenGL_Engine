#pragma once

#include "edt_asset_usages.h"
#include <snk/resource/res_system.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <vector>

// What a re-import that moves a model's animated root would break in the project's other files (#2139). Reads only.
namespace edt::reimport_impact {

	struct referrers {
		std::vector<res::tag> files{};
		bool complete = true;
	};

	// The desc files that use `model`, directly or through one another.
	referrers collect_referrers(const res::tag& model, const std::function<usage_report(const res::tag&)>& find);

	struct file_losses {
		res::tag file{};
		std::size_t edits = 0;
		std::size_t references = 0;
	};

	struct report {
		std::vector<file_losses> files{};
		bool complete = true;
	};

	struct request {
		res::tag model{};
		// The prefab the import is about to write over `model`.
		std::span<const std::byte> planned{};
		std::span<const res::tag> referrers{};
		// What the import writes anew: its own files are not the person's edits.
		std::span<const res::tag> rewritten{};
	};

	// Loads every referrer as it is now and as it would load over the planned prefab, and counts what finds its node
	// only now. `writable` holds the planned prefab under memory:// while it is read. Main thread.
	report find_losses(const scn::ecs_assembler& assembler, res::resource_system& writable, const request& asked);

	std::string describe(const report& found);
}
