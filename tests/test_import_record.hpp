#pragma once
#include <boost/test/unit_test.hpp>
#include "edt_model_import_meta.h"
#include <filesystem>
#include <string>

namespace test_util
{
	// The `.resource` a model export leaves beside `prefab` (below `res_root`) when it wrote `made` there.
	inline void write_import_record(const std::filesystem::path& res_root, const std::string& prefab, const edt::made_files& made)
	{
		edt::model_meta_plan plan = edt::plan_model_meta({ res_root }, res::tag::make(prefab), {}, { "rock.glb", std::string(64, 'a') }, true);
		BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
		BOOST_REQUIRE(edt::set_made(plan, made).empty());
		BOOST_REQUIRE(edt::write_model_meta(res_root, plan).empty());
	}
}
