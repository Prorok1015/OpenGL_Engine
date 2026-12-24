#pragma once
#include "edt_document_creator.h"
#include <snk/model_codec/res_tag.h>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace scn { class prefab_desc; }

namespace edt
{
	struct editor_services;

	// A new base prefab `<name>.prefab.desc` (#1824) in the project's top layer: never over a file of any layer, refused while the project
	// may not be written and for a name the open level has, as a variant is (prefab_variant_creator).
	class prefab_file_creator
	{
	public:
		// `claim`: why a file of that tag may not be made now (open_level_claim), empty when it may.
		explicit prefab_file_creator(document_creator::ports wired, std::function<std::string(const res::tag&)> claim = {})
			: m_ports(std::move(wired)), m_names(m_ports), m_claim(std::move(claim)) {}

		// Why `name` (with or without `.prefab.desc`) cannot be a new prefab of `folder` ('/' separated below res://, empty = the root); empty
		// when it can.
		std::string check(std::string_view folder, std::string_view name) const;

		document_creation create(editor_services& services, std::string_view folder, std::string_view name, const scn::prefab_desc& content) const;

		// What "New Prefab" starts from: one empty node to put components on.
		static scn::prefab_desc blank();

		static constexpr std::string_view file_suffix = ".prefab.desc";

	private:
		document_creator::ports m_ports;
		document_creator m_names;
		std::function<std::string(const res::tag&)> m_claim;
	};

	// What the "New Prefab" and "Create Prefab from Node" windows hold between frames, without ImGui.
	class prefab_create_form
	{
	public:
		using check_fn = std::function<std::string(std::string_view folder, std::string_view name)>;
		// Makes the prefab; the error text, empty when it worked.
		using submit_fn = std::function<std::string(const std::string& folder, const std::string& name)>;

		void open(std::string folder, std::string name, check_fn check, submit_fn submit);

		const std::string& folder() const { return m_folder; }
		const std::string& name() const { return m_name; }
		void set_folder(std::string folder);
		void set_name(std::string name);

		// What is wrong with the folder or the name as of the last change; empty while no name is typed.
		const std::string& problem() const { return m_problem; }
		const std::string& error() const { return m_error; }
		bool can_submit() const { return !m_name.empty() && m_problem.empty(); }
		bool submit();

	private:
		void recheck();

		check_fn m_check;
		submit_fn m_submit;
		std::string m_folder;
		std::string m_name;
		std::string m_problem;
		std::string m_error;
	};
}
