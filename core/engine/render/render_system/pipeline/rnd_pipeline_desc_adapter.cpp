#include "rnd_pipeline_desc_adapter.h"
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_system.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_json_body.h>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	bool is_safe_engine_relative(std::string_view relative)
	{
		if (relative.empty() || relative.front() == '/' || relative.front() == '\\'
			|| relative.find("://") != std::string_view::npos) {
			return false;
		}
		std::size_t begin = 0;
		while (begin <= relative.size()) {
			const std::size_t end = relative.find_first_of("/\\", begin);
			const std::string_view part = relative.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
			if (part == "..") {
				return false;
			}
			if (end == std::string_view::npos) {
				break;
			}
			begin = end + 1;
		}
		return true;
	}

	// Resolves `engine://<rel>` through `engine_file` (`res://<rel>` when `engine://` is not mounted).
	res::tag resolve_engine_tag(const res::resource_system& resources, const res::tag& tag)
	{
		if (tag.protocol() == res::tag::engine && !resources.serves(res::tag::engine)
			&& is_safe_engine_relative(tag.relative())) {
			return resources.engine_file(tag.relative());
		}
		return tag;
	}

	std::optional<res::tag> read_parent_at(const res::tag& owner_tag, const json::object& obj, std::string_view json_path)
	{
		const json::value* field = obj.if_contains("__parent");
		if (!field) {
			return std::nullopt;
		}
		res::tag parent_tag;
		if (field->is_string()) {
			const std::string_view text{ field->as_string().data(), field->as_string().size() };
			if (text.empty()) {
				throw res::load_error(res::diagnostic_kind::missing_parent, json_path,
					std::format("desc '{}': empty '__parent'", owner_tag.view()));
			}
			parent_tag = res::tag{ text };
		} else if (const auto ref = res::reference_from_json(*field); ref && ref->path.is_valid()) {
			parent_tag = ref->path;
		} else {
			throw res::load_error(res::diagnostic_kind::missing_parent, json_path,
				std::format("desc '{}': invalid '__parent'", owner_tag.view()));
		}

		if (parent_tag.protocol().empty()) {
			throw res::load_error(res::diagnostic_kind::reference, json_path,
				std::format("desc '{}': {}", owner_tag.view(), res::no_protocol_reason(parent_tag)));
		}
		if (parent_tag == owner_tag) {
			throw res::load_error(res::diagnostic_kind::cycle, json_path,
				std::format("desc '{}': '__parent' cycle through '{}'", owner_tag.view(), parent_tag.view()));
		}
		if (std::string why = res::reference_problem(parent_tag, owner_tag.protocol()); !why.empty()) {
			throw res::load_error(res::diagnostic_kind::reference, json_path,
				std::format("desc '{}': {}", owner_tag.view(), why));
		}
		return parent_tag;
	}
}

// ---------------------------------------------------------------------------
// pass_desc_adapter
// ---------------------------------------------------------------------------

rnd::pass_desc_adapter::pass_desc_adapter(::res::resource_system& res_system, ::desc::desc_system& desc_system)
	: m_resources(res_system)
	, m_desc_system(desc_system)
	, m_descs(res_system, desc_system)
{
}

std::vector<::res::res_dep> rnd::pass_desc_adapter::collect_dependencies(const ::res::tag& tag,
	const std::vector<std::byte>& raw_data) const
{
	constexpr std::string_view marker = "\"__parent\"";
	const std::string_view text(reinterpret_cast<const char*>(raw_data.data()), raw_data.size());
	if (text.find(marker) == std::string_view::npos) {
		return {};
	}
	const json::object body = ::res::parse_json_body(tag.view(), raw_data);
	if (const auto parent = read_parent_at(tag, body, "/__parent")) {
		auto dep = ::res::make_dep<rnd::pass_desc>(resolve_engine_tag(m_resources, *parent));
		dep.failure_kind = ::res::diagnostic_kind::missing_parent;
		dep.json_path = "/__parent";
		return { std::move(dep) };
	}
	return {};
}

std::shared_ptr<::res::resource_entry> rnd::pass_desc_adapter::deserialize(const ::res::tag& tag,
	const std::vector<std::byte>& raw_data) const
{
	return deserialize(tag, raw_data, ::res::res_deps{});
}

std::shared_ptr<::res::resource_entry> rnd::pass_desc_adapter::deserialize(const ::res::tag& tag,
	const std::vector<std::byte>& raw_data, const ::res::res_deps& deps) const
{
	json::object json_body = ::res::parse_json_body(tag.view(), raw_data);
	try {
		m_desc_system.migrate_tree(json_body, tag.view());
	} catch (const std::exception& e) {
		throw ::res::load_error(::res::diagnostic_kind::load, "", std::format("desc '{}': {}", tag.view(), e.what()));
	}

	const json::value* type_val = json_body.if_contains("__type");
	if (!type_val || !type_val->is_string()) {
		throw ::res::load_error(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("desc '{}': missing or non-string '__type' field", tag.view()));
	}
	const std::string_view type_id{ type_val->as_string().data(), type_val->as_string().size() };
	if (type_id != rnd::pass_desc::__type) {
		throw ::res::load_error(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("desc '{}' is a '{}', not a pass_desc", tag.view(), type_id));
	}

	if (const auto field_err = check_pass_json_fields(json_body, false)) {
		throw ::res::load_error(::res::diagnostic_kind::schema, field_err->first,
			std::format("desc '{}': {}", tag.view(), field_err->second));
	}

	auto instance = std::dynamic_pointer_cast<rnd::pass_desc>(
		m_desc_system.create_instance(rnd::pass_desc::__type, tag));
	if (!instance) {
		throw ::res::load_error(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("desc '{}': 'pass_desc' is not registered", tag.view()));
	}

	if (const auto parent = read_parent_at(tag, json_body, "/__parent")) {
		const ::res::tag resolved_parent = resolve_engine_tag(m_resources, *parent);
		const auto parent_desc = deps.get<rnd::pass_desc>(resolved_parent);
		if (!parent_desc) {
			throw ::res::load_error(::res::diagnostic_kind::missing_parent, "/__parent",
				std::format("desc '{}': failed to load '__parent' '{}'", tag.view(), parent->view()));
		}
		parent_desc->copy_to(*instance);
		instance->set_parent(*parent);
	}

	instance->deserialize(m_desc_system, json_body);

	if (auto guid_it = json_body.find("__guid"); guid_it != json_body.end() && guid_it->value().is_string()) {
		instance->set_guid(json::value_to<std::string>(guid_it->value()));
	}
	return instance;
}

std::vector<std::byte> rnd::pass_desc_adapter::serialize(const ::res::tag& tag,
	const std::shared_ptr<::res::resource_entry>& resource) const
{
	return m_descs.serialize(tag, resource);
}

// ---------------------------------------------------------------------------
// pipeline_desc_adapter
// ---------------------------------------------------------------------------

rnd::pipeline_desc_adapter::pipeline_desc_adapter(::res::resource_system& res_system, ::desc::desc_system& desc_system)
	: m_resources(res_system)
	, m_desc_system(desc_system)
	, m_descs(res_system, desc_system)
{
}

std::vector<::res::res_dep> rnd::pipeline_desc_adapter::collect_dependencies(const ::res::tag& tag,
	const std::vector<std::byte>& raw_data) const
{
	constexpr std::string_view marker = "\"__parent\"";
	const std::string_view text(reinterpret_cast<const char*>(raw_data.data()), raw_data.size());
	if (text.find(marker) == std::string_view::npos) {
		return {};
	}

	const json::object body = ::res::parse_json_body(tag.view(), raw_data);
	std::vector<::res::res_dep> deps;

	if (const auto root_parent = read_parent_at(tag, body, "/__parent")) {
		auto dep = ::res::make_dep<rnd::pipeline_desc>(resolve_engine_tag(m_resources, *root_parent));
		dep.failure_kind = ::res::diagnostic_kind::missing_parent;
		dep.json_path = "/__parent";
		deps.push_back(std::move(dep));
	}

	if (const json::value* passes_val = body.if_contains("passes"); passes_val && passes_val->is_array()) {
		const json::array& arr = passes_val->as_array();
		for (std::size_t i = 0; i < arr.size(); ++i) {
			if (!arr[i].is_object()) {
				continue;
			}
			const std::string ptr = std::format("/passes/{}/__parent", i);
			if (const auto pass_parent = read_parent_at(tag, arr[i].as_object(), ptr)) {
				auto dep = ::res::make_dep<rnd::pass_desc>(resolve_engine_tag(m_resources, *pass_parent));
				dep.failure_kind = ::res::diagnostic_kind::missing_parent;
				dep.json_path = ptr;
				deps.push_back(std::move(dep));
			}
		}
	}

	return deps;
}

std::shared_ptr<::res::resource_entry> rnd::pipeline_desc_adapter::deserialize(const ::res::tag& tag,
	const std::vector<std::byte>& raw_data) const
{
	return deserialize(tag, raw_data, ::res::res_deps{});
}

std::shared_ptr<::res::resource_entry> rnd::pipeline_desc_adapter::deserialize(const ::res::tag& tag,
	const std::vector<std::byte>& raw_data, const ::res::res_deps& deps) const
{
	json::object json_body = ::res::parse_json_body(tag.view(), raw_data);
	try {
		m_desc_system.migrate_tree(json_body, tag.view());
	} catch (const std::exception& e) {
		throw ::res::load_error(::res::diagnostic_kind::load, "", std::format("desc '{}': {}", tag.view(), e.what()));
	}

	const json::value* type_val = json_body.if_contains("__type");
	if (!type_val || !type_val->is_string()) {
		throw ::res::load_error(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("desc '{}': missing or non-string '__type' field", tag.view()));
	}
	const std::string_view type_id{ type_val->as_string().data(), type_val->as_string().size() };
	if (type_id != rnd::pipeline_desc::__type) {
		throw ::res::load_error(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("desc '{}' is a '{}', not a pipeline_desc", tag.view(), type_id));
	}

	auto pipeline = std::dynamic_pointer_cast<rnd::pipeline_desc>(
		m_desc_system.create_instance(rnd::pipeline_desc::__type, tag));
	if (!pipeline) {
		throw ::res::load_error(::res::diagnostic_kind::unknown_type, "/__type",
			std::format("desc '{}': 'pipeline_desc' is not registered", tag.view()));
	}

	if (const auto root_parent = read_parent_at(tag, json_body, "/__parent")) {
		const ::res::tag resolved_parent = resolve_engine_tag(m_resources, *root_parent);
		const auto parent_pipeline = deps.get<rnd::pipeline_desc>(resolved_parent);
		if (!parent_pipeline) {
			throw ::res::load_error(::res::diagnostic_kind::missing_parent, "/__parent",
				std::format("desc '{}': failed to load '__parent' '{}'", tag.view(), root_parent->view()));
		}
		parent_pipeline->copy_to(*pipeline);
		pipeline->set_parent(*root_parent);
	}

	pipeline->deserialize(m_desc_system, json_body);

	if (auto guid_it = json_body.find("__guid"); guid_it != json_body.end() && guid_it->value().is_string()) {
		pipeline->set_guid(json::value_to<std::string>(guid_it->value()));
	}

	auto resolve_problems = resolve_pipeline_passes(m_desc_system, *pipeline,
		[this, &deps](const ::res::tag& parent_tag, std::string* failure_code, std::string* failure_reason) -> const rnd::pass_desc* {
			const ::res::tag resolved = resolve_engine_tag(m_resources, parent_tag);
			const auto found = deps.get<rnd::pass_desc>(resolved);
			if (!found) {
				if (failure_code) {
					*failure_code = "pipeline/missing_parent";
				}
				if (failure_reason) {
					*failure_reason = std::format("failed to load '__parent' '{}'", parent_tag.view());
				}
				return nullptr;
			}
			return found.get();
		});

	pipeline->parse_problems.insert(pipeline->parse_problems.end(), resolve_problems.begin(), resolve_problems.end());
	const std::vector<pipeline_problem> problems = validate_pipeline(*pipeline);
	if (!problems.empty()) {
		if (auto* current_scope = ::res::load_scope::current(); current_scope && current_scope->block()) {
			for (std::size_t i = 1; i < problems.size(); ++i) {
				::res::add_while_unsettled(*current_scope->block(), ::res::diagnostic{
					::res::diagnostic_severity::error,
					problems[i].code,
					{},
					problems[i].json_pointer,
					problems[i].message,
				});
			}
		}
		throw ::res::load_error(problems.front().code, problems.front().json_pointer,
			std::format("pipeline '{}': {}", tag.view(), problems.front().message));
	}

	return pipeline;
}

std::vector<std::byte> rnd::pipeline_desc_adapter::serialize(const ::res::tag& tag,
	const std::shared_ptr<::res::resource_entry>& resource) const
{
	return m_descs.serialize(tag, resource);
}
