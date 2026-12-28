#include "edt_data_document.h"
#include "edt_json_change.h"
#include "edt_code_commands.h"
#include "edt_desc_file_commands.h"
#include "edt_embedded_desc.h"
#include "edt_embedded_references.h"
#include "edt_imported_clip.h"
#include "edt_override_edit.h"
#include "edt_schema_inspector.h"
#include "edt_version_notice.h"
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_json_same.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/model_codec/res_reference.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/res_system.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_pretty_json.h>
#include <boost/json/parse.hpp>
#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string_view>
#include <span>
#include <unordered_set>
#include <memory>
#include <vector>

namespace
{
	namespace json = boost::json;

	constexpr std::size_t k_max_chain = 16;

	std::string_view stem_of(const res::tag& tag)
	{
		std::string_view name = tag.pure_name();
		if (const auto slash = name.find_last_of('/'); slash != std::string_view::npos) {
			name.remove_prefix(slash + 1);
		}
		if (const auto dot = name.find('.'); dot != std::string_view::npos) {
			name.remove_suffix(name.size() - dot);
		}
		return name;
	}

	std::string where(const res::tag& file, std::string_view pointer = {})
	{
		return std::format("'{}'{}{}", file.view(), pointer.empty() ? "" : " ", pointer);
	}

	// An object typed inside the tree whose version is below the engine's (the traversal of migrate_tree: numeric arrays hold no
	// descs). The root is judged apart.
	bool has_outdated_typed(const desc::desc_system& descs, const json::value& value, bool is_root)
	{
		if (value.is_object()) {
			const json::object& object = value.as_object();
			if (!is_root) {
				if (const json::value* type = object.if_contains("__type"); type && type->is_string()) {
					int version = 1;
					if (const json::value* stored = object.if_contains("__version"); stored && stored->is_int64()) {
						version = static_cast<int>(std::clamp<std::int64_t>(stored->as_int64(), 1, std::numeric_limits<int>::max()));
					}
					if (version < descs.current_version(std::string{ type->as_string() })) {
						return true;
					}
				}
			}
			for (const auto& member : object) {
				if (has_outdated_typed(descs, member.value(), false)) return true;
			}
		} else if (value.is_array()) {
			const json::array& array = value.as_array();
			if (!array.empty() && array.front().is_number()) return false;
			for (const json::value& element : array) {
				if (has_outdated_typed(descs, element, false)) return true;
			}
		}
		return false;
	}

	// The parent the engine loads (desc::desc_system::parent_of, #964): the file that holds its guid now, else its
	// path.
	std::optional<res::tag> parent_of(const json::object& body, const res::tag& file,
		const res::resource_system* resources, std::string& error)
	{
		const json::value* field = body.if_contains("__parent");
		if (!field) {
			return std::nullopt;
		}
		const auto refuse = [&] {
			error = std::format("{} /__parent: a parent is written as res://<path> (a path inside the project)", where(file));
			return std::nullopt;
		};
		const std::optional<res::reference> read = res::reference_from_json(*field);
		if (!read) {
			return refuse();
		}
		// The text as written: res::tag turns a backslash into a slash.
		std::string_view written;
		if (const json::string* text = field->if_string()) {
			written = std::string_view{ *text };
		} else if (const json::value* path = field->as_object().if_contains("path")) {
			written = std::string_view{ path->as_string() };
		}
		if (!written.empty() && !written.starts_with("res://")) {
			return refuse();
		}
		const res::tag parent = resources ? resources->resolve_reference(*read) : read->path;
		if (!parent.is_valid() && !read->guid.is_nil()) {
			error = std::format("{} /__parent: '__parent' names the guid {}, which no file holds, and no path",
				where(file), res::to_text(read->guid));
			return std::nullopt;
		}
		if (!parent.view().starts_with("res://")) {
			return refuse();
		}
		return parent;
	}
}

// Not in an anonymous namespace: the ASan unit_tests does not link with a catch of a TU-local type (cmake/Sanitizers.cmake).
namespace edt_data_document_detail
{
	// Thrown out of a change the document cannot take back (a snapshot of another __type or __parent): the history has not moved.
	struct restore_refused {};
}

namespace
{
	using edt_data_document_detail::restore_refused;

	// The JSON pointers of the leaves two snapshots of `own` differ at: a changed or added or removed key, or a value that
	// is not an object on both sides (an array, a scalar) as a whole.
	void collect_changes(const std::string& prefix, const json::value& before, const json::value& after, std::vector<std::string>& out)
	{
		const json::object* was = before.if_object();
		const json::object* now = after.if_object();
		if (was && now) {
			for (const auto& entry : *now) {
				const std::string pointer = prefix + "/" + res::json_pointer_token(std::string_view{ entry.key() });
				if (const json::value* old = was->if_contains(entry.key())) {
					collect_changes(pointer, *old, entry.value(), out);
				} else {
					out.push_back(pointer);
				}
			}
			for (const auto& entry : *was) {
				if (!now->contains(entry.key())) out.push_back(prefix + "/" + res::json_pointer_token(std::string_view{ entry.key() }));
			}
			return;
		}
		if (!(before == after)) out.push_back(prefix.empty() ? std::string{ "/" } : prefix);
	}

	std::string edit_label(const std::vector<std::string>& pointers)
	{
		if (pointers.size() == 1) {
			const std::size_t slash = pointers.front().rfind('/');
			const std::string name = slash == std::string::npos ? pointers.front() : pointers.front().substr(slash + 1);
			return name.empty() ? std::string{ "Edit" } : "Edit " + name;
		}
		return std::format("Edit {} fields", pointers.size());
	}

	// The rewrites between the state one record left and the one the next was made on. They are independent places, so
	// each is taken back or put on its own, and redo puts back exactly those undo took.
	struct history_link
	{
		edt::json_change change;
		std::vector<bool> taken;
	};

	// What one edit did to `own`: the subtrees it changed (#1988). The patch applies to the history's state, the exact one
	// the edit was made on, which a save never touches. Between two records that state and the one the next edit was made
	// on differ when `own` changed without an edit (a save writes it in its canonical form): both records hold that link,
	// so undo stops at the state the next edit saw and redo goes on from it, as two full snapshots would.
	class data_change final : public edt::history_change
	{
	public:
		data_change(edt::data_document& document, const json::object& before, const json::object& after, std::vector<std::string> keys)
			: m_document(document), m_change(edt::json_change::between(before, after)), m_keys(std::move(keys)) {}

		// Records the link from the state `previous` left to the one `next` was made on; `previous` may be null. After an
		// undo the history's state is not yet what `previous` left, so it is asked for that.
		static void join(data_change* previous, data_change& next, const json::object& state, const json::object& made_on)
		{
			edt::json_change rewrites = edt::json_change::between(previous ? previous->history_state() : state, made_on);
			std::shared_ptr<history_link> link;
			if (!rewrites.empty()) link = std::make_shared<history_link>(history_link{ std::move(rewrites), {} });
			if (previous) previous->m_link_after = link;
			next.m_link_before = std::move(link);
		}

		void undo() override
		{
			// Only the undo of the record before this one, after this one, takes rewrites that redo() has to put back.
			if (m_link_before) m_link_before->taken.clear();
			json::object state = m_document.history_state();
			if (m_link_after) m_link_after->taken = m_link_after->change.apply_held(state, false);
			if (!m_change.apply(state, false)) {
				throw restore_refused{};
			}
			m_document.put_history_state(std::move(state));
		}

		void redo() override
		{
			json::object state = m_document.history_state();
			if (m_link_before) m_link_before->change.apply_held(state, true, &m_link_before->taken);
			if (!m_change.apply(state, true)) {
				throw restore_refused{};
			}
			m_document.put_history_state(std::move(state));
		}

		const std::vector<std::string>& keys() const override { return m_keys; }
		// A rollback out of order: what this edit left must still be there.
		std::optional<std::string> undo_conflict() const override
		{
			// A save between later records may have written what this one left in another form (a path into {guid, path}):
			// their links are taken back first.
			json::object state = m_document.history_state();
			const std::span records{ m_document.history().records().data(), m_document.history().position() };
			for (auto record = records.rbegin(); record != records.rend(); ++record) {
				for (auto change = record->changes.rbegin(); change != record->changes.rend(); ++change) {
					const auto* later = dynamic_cast<const data_change*>(change->get());
					if (later && later->serial() > serial()) later->unlink(state);
				}
			}
			unlink(state);
			if (m_change.holds(state, false) && !breaks_the_document()) return std::nullopt;
			return m_keys.empty() ? std::string{ "/" } : m_keys.front();
		}

	private:
		// Someone's later edit may rest on what this one made (a key past the duration the clip had before).
		bool breaks_the_document() const
		{
			const edt::data_document::state_problems* problems = m_document.rollback_problems();
			if (!problems) return false;
			json::object undone = history_state();
			if (!m_change.apply(undone, false)) return false;
			std::vector<std::string> before = (*problems)(m_document.history_state());
			for (const std::string& problem : (*problems)(undone)) {
				const auto known = std::ranges::find(before, problem);
				if (known == before.end()) return true;
				before.erase(known);
			}
			return false;
		}

		void unlink(json::object& state) const
		{
			if (m_link_after) m_link_after->change.apply_held(state, false);
		}

		// The history's state as this record left it.
		json::object history_state() const
		{
			json::object state = m_document.history_state();
			unlink(state);
			return state;
		}

		edt::data_document& m_document;
		edt::json_change m_change;
		std::shared_ptr<history_link> m_link_before;
		std::shared_ptr<history_link> m_link_after;
		std::vector<std::string> m_keys;
	};
}

edt::data_document::data_document(editor_services& services, desc_file_layout files)
	: m_services(services)
	, m_files(std::move(files))
{
}

const desc::type_schema* edt::data_document::schema() const
{
	const desc::desc_system* descs = m_services.descs();
	return descs ? descs->find_schema(m_type) : nullptr;
}

edt::open_result edt::data_document::read_file(const res::tag& file, json::object& out, std::string& version, desc_file_read* checks,
	loaded* migration) const
{
	res::resource_system* resources = m_services.resources();
	desc::desc_system* descs = m_services.descs();
	if (!resources || !descs) {
		return open_result::failure("the project resources are not available");
	}
	desc_file_read read = read_desc_file(*resources, *descs, m_files, file);
	if (checks) {
		checks->located = read.located;
		checks->missing = read.missing;
		checks->top_layer = read.top_layer;
		checks->engine_layer = read.engine_layer;
		checks->in_open_level = read.in_open_level;
		checks->version = read.version;
	}
	if (!read.error.empty()) {
		return open_result::failure(std::format("{} {}", where(file), read.error));
	}
	const std::string_view text(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
	boost::system::error_code parse_error;
	json::parse_options options;
	options.max_depth = 128;
	json::value parsed = json::parse(text, parse_error, {}, options);
	if (parse_error || !parsed.is_object()) {
		return open_result::failure(std::format("{} is not a JSON object{}{}", where(file), parse_error ? ": " : "", parse_error ? parse_error.message() : std::string{}));
	}
	std::vector<desc::migration_warning> warnings;
	try {
		// A file newer than this editor is not opened: what it holds that the engine does not know would be hidden, and a save
		// would drop it. The message names the pointer and both versions; the nested objects are judged by migrate_tree.
		const json::object& root = parsed.as_object();
		const json::value* type = root.if_contains("__type");
		int raw = 1;
		if (const json::value* stored = root.if_contains("__version")) {
			if (stored->is_int64() && stored->as_int64() >= 1 && stored->as_int64() <= std::numeric_limits<int>::max()) {
				raw = static_cast<int>(stored->as_int64());
			} else if (stored->is_uint64() && stored->as_uint64() <= static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
				raw = static_cast<int>(stored->as_uint64());
			}
		}
		if (type && type->is_string()) {
			const std::string type_name{ type->as_string() };
			if (const int current = descs->current_version(type_name); raw > current) {
				return open_result::failure(std::format("{} version {} is newer than this editor knows ({}) for '{}': update the editor",
					where(file, "/__version"), raw, current, type_name));
			}
		}
		if (migration) {
			migration->file_version = raw;
			migration->nested_outdated = has_outdated_typed(*descs, parsed, true);
		}
		descs->migrate_tree(parsed.as_object(), file.view(), warnings);
	} catch (const std::exception& e) {
		return open_result::failure(std::format("{}: {}", where(file), e.what()));
	}
	out = std::move(parsed.as_object());
	version = code_version_of(read.bytes);
	if (migration) {
		for (const desc::migration_warning& warning : warnings) {
			migration->notes.push_back(std::format("{} v{} -> v{}: {}", warning.type, warning.from_version, warning.from_version + 1, warning.message));
		}
	}
	return open_result::ok();
}

edt::open_result edt::data_document::load(const res::tag& file, loaded& out) const
{
	desc::desc_system* descs = m_services.descs();
	if (!descs) {
		return open_result::failure("the project resources are not available");
	}

	desc_file_read checks;
	if (open_result read = read_file(file, out.own, out.version, &checks, &out); !read.opened) {
		return read;
	}
	const auto lower_layer = [&file] {
		return open_result::not_a_document(std::format("{} belongs to a lower layer (the engine or a package), not to the project's own res/", where(file)));
	};
	if (!checks.top_layer && !checks.engine_layer) {
		return lower_layer();
	}
	if (checks.in_open_level) {
		return open_result::not_a_document(std::format("{} belongs to the open level (its file or one of its worlds)", where(file)));
	}
	const json::value* type_field = out.own.if_contains("__type");
	if (!type_field || !type_field->is_string()) {
		return open_result::not_a_document(std::format("{} /__type: missing or not a string", where(file)));
	}
	out.type = std::string{ type_field->as_string() };
	if (!checks.top_layer) {
		// The engine's own pipeline and passes are shown, read-only: a project's pipeline is made from them (#1751). Nothing else of a lower layer is.
		if (out.type != rnd::pipeline_desc::__type && out.type != rnd::pass_desc::__type) {
			return lower_layer();
		}
		out.read_only = std::format("{} is the engine's own file: it is shown read-only", where(file));
	}
	out.current_version = descs->current_version(out.type);
	const desc::type_schema* type_schema = descs->find_schema(out.type);
	if (!type_schema) {
		return open_result::not_a_document(std::format("{} /__type: '{}' has no schema, so it cannot be edited as data", where(file), out.type));
	}
	if (!type_schema->is_document) {
		return open_result::not_a_document(std::format("{} /__type: '{}' is not a data document type", where(file), out.type));
	}
	return resolve_chain(file, out.own, out.type, out.inherited, out.parents, out.layers);
}

edt::open_result edt::data_document::resolve_chain(const res::tag& file, const json::object& own, const std::string& type,
	json::object& inherited, std::vector<res::tag>& parents, std::vector<json::object>& layers,
	std::vector<res::tag>* unsaved) const
{
	std::vector<json::object> chain;
	parents.clear();
	std::unordered_set<std::string> seen{ std::string{ file.view() } };
	res::tag current_tag = file;
	json::object current = own;
	while (true) {
		std::string error;
		const std::optional<res::tag> parent = parent_of(current, current_tag, m_services.resources(), error);
		if (!error.empty()) {
			return open_result::failure(std::move(error));
		}
		if (!parent) {
			break;
		}
		if (!seen.insert(std::string{ parent->view() }).second) {
			return open_result::failure(std::format("{} /__parent: '__parent' cycle through '{}'", where(current_tag), parent->view()));
		}
		if (chain.size() >= k_max_chain) {
			return open_result::failure(std::format("{} /__parent: the chain has more than {} parents", where(file), k_max_chain));
		}
		parents.push_back(*parent);
		json::object loaded_parent;
		std::string ignored;
		if (const json::object* open = unsaved && m_open_parents ? m_open_parents(*parent) : nullptr) {
			loaded_parent = *open;
			unsaved->push_back(*parent);
		} else if (open_result read = read_file(*parent, loaded_parent, ignored); !read.opened) {
			return open_result::failure(std::format("{} /__parent: {}", where(current_tag), read.error));
		}
		const json::value* parent_type = loaded_parent.if_contains("__type");
		if (!parent_type || !parent_type->is_string() || std::string_view{ parent_type->as_string() } != type) {
			return open_result::failure(std::format("{} /__parent: '{}' is of another type than '{}'", where(current_tag), parent->view(), type));
		}
		current_tag = *parent;
		current = loaded_parent;
		chain.push_back(std::move(loaded_parent));
	}

	layers.clear();
	for (const json::object& file_data : chain) {
		json::object layer;
		for (const auto& member : file_data) {
			if (!member.key().starts_with("__")) {
				layer.insert_or_assign(member.key(), member.value());
			}
		}
		layers.push_back(std::move(layer));
	}
	inherited.clear();
	const desc::desc_system* descs = m_services.descs();
	const desc::type_schema* schema = descs ? descs->find_schema(type) : nullptr;
	for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
		if (schema) {
			override_edit::merge_layer(descs->schemas(), *schema, inherited, *it);
		} else {
			desc::json_deep_merge(inherited, *it);
		}
	}
	return open_result::ok();
}

void edt::data_document::apply(const res::tag& file, loaded&& state)
{
	m_source = file;
	m_title = std::string{ stem_of(file) };
	m_type = std::move(state.type);
	m_own = std::move(state.own);
	m_saved_own = m_own;
	commit_to_own();
	m_history.clear();
	++m_loads;
	m_history_state = m_own;
	m_history_problem.clear();
	m_history.mark_saved();
	m_inherited = std::move(state.inherited);
	m_version = std::move(state.version);
	m_parents = std::move(state.parents);
	m_nested_outdated = state.nested_outdated;
	m_file_version = state.file_version;
	m_current_version = state.current_version;
	m_migration_notes = std::move(state.notes);
	m_version_confirmed = false;
	m_read_only = std::move(state.read_only);
	m_parent_layers = std::move(state.layers);
	m_chain_problem.clear();
	m_disk.clear();
	refresh_shown_chain(true);
	refresh_import();
	++m_generation;
	watch_files();
}

bool edt::data_document::refresh_import()
{
	res::tag from = !m_embedded && m_files.top_layer ? imported_with(m_files.top_layer(), m_source) : res::tag{};
	if (from == m_imported_from) return false;
	m_imported_from = std::move(from);
	return true;
}

bool edt::data_document::refresh_shown_chain(bool files_changed)
{
	const auto is_open = [this](const res::tag& file) { return m_open_parents(file) != nullptr; };
	const bool any_open = m_open_parents
		&& (std::ranges::any_of(m_parents, is_open) || std::ranges::any_of(m_shown_parents, is_open));
	// Nothing open and nothing shown from an open one: the shown chain already is the files' one (no copy a frame).
	if (!any_open && !files_changed && m_unsaved_parents.empty()) return false;
	json::object inherited;
	std::vector<res::tag> parents;
	std::vector<json::object> layers;
	std::vector<res::tag> unsaved;
	bool from_open = false;
	if (any_open) {
		const res::tag& origin = m_embedded ? m_embedded->origin : m_source;
		// A chain the open parents break (a cycle through an edited __parent) shows the files' one.
		from_open = resolve_chain(origin, m_own, m_type, inherited, parents, layers, &unsaved).opened
			&& !unsaved.empty();
	}
	if (!from_open) {
		inherited = m_inherited;
		parents = m_parents;
		layers = m_parent_layers;
		unsaved.clear();
	}
	const bool changed = !(inherited == m_shown_inherited) || layers != m_shown_layers || parents != m_shown_parents
		|| unsaved != m_unsaved_parents;
	m_shown_inherited = std::move(inherited);
	m_shown_parents = std::move(parents);
	m_shown_layers = std::move(layers);
	m_unsaved_parents = std::move(unsaved);
	return changed;
}

void edt::data_document::refresh_parents()
{
	if (!m_open) return;
	const auto is_open = [this](const res::tag& file) { return m_open_parents && m_open_parents(file) != nullptr; };
	// A parent that was shown from its document and is not any more was saved or closed: its file is read now, not
	// when its watch reports the write, so the window never shows the file as it was before the save.
	if (!m_unsaved_parents.empty() && !std::ranges::any_of(m_unsaved_parents, is_open)) {
		on_changed(res::tag{});
		return;
	}
	if (!refresh_shown_chain(false)) return;
	++m_generation;
	announce();
}

edt::open_result edt::data_document::open(const res::tag& file)
{
	m_open = false;
	m_embedded.reset();
	unwatch_files();
	loaded state;
	if (open_result result = load(file, state); !result.opened) {
		return result;
	}
	apply(file, std::move(state));
	m_open = true;
	return open_result::ok();
}

edt::open_result edt::data_document::open_embedded(embedded_value from)
{
	m_open = false;
	m_embedded.reset();
	unwatch_files();
	desc::desc_system* descs = m_services.descs();
	if (!descs) {
		return open_result::failure("the project resources are not available");
	}
	const std::string label = from.label.empty() ? std::string{ "value" } : from.label;
	const res::tag origin{ std::format("memory://editor/embedded/{}", label) };
	loaded state;
	const json::object owner_value = from.value;
	state.own = std::move(from.value);
	const json::value* type_field = state.own.if_contains("__type");
	if (!type_field || !type_field->is_string()) {
		return open_result::not_a_document(std::format("'{}' /__type: missing or not a string", label));
	}
	state.type = std::string{ type_field->as_string() };
	state.current_version = descs->current_version(state.type);
	const desc::type_schema* type_schema = descs->find_schema(state.type);
	if (!type_schema || !type_schema->is_document) {
		return open_result::not_a_document(std::format("'{}' /__type: '{}' is not a data document type", label, state.type));
	}
	int raw = 1;
	if (const json::value* stored = state.own.if_contains("__version"); stored && stored->is_int64() && stored->as_int64() >= 1
		&& stored->as_int64() <= std::numeric_limits<int>::max()) {
		raw = static_cast<int>(stored->as_int64());
	}
	if (raw > state.current_version) {
		return open_result::failure(std::format("'{}' /__version: {} is newer than this editor knows ({}) for '{}': update the editor",
			label, raw, state.current_version, state.type));
	}
	try {
		std::vector<desc::migration_warning> warnings;
		descs->migrate_tree(state.own, label, warnings);
		for (const desc::migration_warning& warning : warnings) {
			state.notes.push_back(std::format("{} v{} -> v{}: {}", warning.type, warning.from_version, warning.from_version + 1, warning.message));
		}
	} catch (const std::exception& e) {
		return open_result::failure(std::format("'{}': {}", label, e.what()));
	}
	// The record is the owner's data: it is brought to the current version on the next write, with nothing to confirm.
	state.file_version = state.current_version;
	std::string chain_problem;
	if (open_result chain = resolve_chain(origin, state.own, state.type, state.inherited, state.parents, state.layers); !chain.opened) {
		chain_problem = std::move(chain.error);
		state.inherited.clear();
		state.layers.clear();
	}
	m_embedded = embedded_state{};
	m_embedded->sink = std::move(from.sink);
	m_embedded->reread = std::move(from.reread);
	m_embedded->stale = std::move(from.stale);
	m_embedded->origin = origin;
	m_embedded->owner_value = owner_value;
	apply(res::tag{}, std::move(state));
	m_title = label;
	m_chain_problem = std::move(chain_problem);
	m_open = true;
	// What "unchanged" means is judged by this form: the value as it was given, canonical over the parents it has now.
	m_embedded->saved_canonical = embedded_canonical_of(m_own);
	return open_result::ok();
}

json::object edt::data_document::embedded_canonical_of(const json::object& own) const
{
	const desc::desc_system* descs = m_services.descs();
	const res::resource_system* resources = m_services.resources();
	const desc::type_schema* type_schema = schema();
	if (!m_embedded || !descs || !resources || !type_schema) {
		return own;
	}
	json::object fields;
	for (const auto& member : own) {
		if (!member.key().starts_with("__")) {
			fields.insert_or_assign(member.key(), member.value());
		}
	}
	// The path as a string, as EPIC-82 8.1 says (write_references skips a nested `__parent`); the desc adapter reads
	// that form as a path too (#964).
	std::string parent;
	if (const json::value* field = own.if_contains("__parent")) {
		if (const std::optional<res::reference> read = res::reference_from_json(*field)) {
			parent = std::string{ read->path.view() };
		}
	}
	json::object base;
	for (const auto& member : m_inherited) {
		base.insert_or_assign(member.key(), member.value());
	}
	return canonical_embedded_value(descs->schemas(), *type_schema, fields, base, m_current_version, parent,
		asset_reference_normalizer(*resources, m_embedded->owner_value));
}

edt::data_document::embedded_form edt::data_document::embedded_canonical() const
{
	embedded_form out;
	const desc::desc_system* descs = m_services.descs();
	const res::resource_system* resources = m_services.resources();
	if (!m_embedded || !descs || !resources || !schema()) {
		out.error = "the value cannot be written: the project resources or its type are not available";
		return out;
	}
	out.value = embedded_canonical_of(m_own);
	const json::value checked(out.value);
	const desc_tree_check problems = validate_desc_tree(*descs, checked, m_embedded->origin.view(), resources, reference_rule::person);
	for (const res::diagnostic& item : problems.problems) {
		if (item.severity == res::diagnostic_severity::error) {
			out.error = std::format("'{}' {}: {}", m_title, item.json_path, item.reason);
			out.value.clear();
			return out;
		}
	}
	return out;
}

bool edt::data_document::embedded_dirty() const
{
	if (!differs(m_dirty, m_saved_own)) {
		return false;
	}
	if (!m_embedded->dirty_cache || m_embedded->dirty_cache_generation != m_generation) {
		m_embedded->dirty_cache = !desc::same_json(embedded_canonical_of(m_own), m_embedded->saved_canonical);
		m_embedded->dirty_cache_generation = m_generation;
	}
	return *m_embedded->dirty_cache;
}

bool edt::data_document::differs(std::optional<comparison>& held, const json::object& other) const
{
	if (!held || held->generation != m_generation) {
		held = comparison{ m_generation, !desc::same_json(m_own, other) };
	}
	return held->differs;
}

bool edt::data_document::has_pending_edit() const
{
	if (!m_open || !differs(m_pending, m_committed_own)) {
		return false;
	}
	if (!m_embedded) {
		return true;
	}
	// The same asset chosen again, or a value that means what it did, is no step of the history. Asked several times a frame, and
	// while a value is dragged: the canonical forms are made once per generation.
	if (!m_embedded->pending_cache || m_embedded->pending_cache_generation != m_generation) {
		m_embedded->pending_cache = !desc::same_json(embedded_canonical_of(m_own), embedded_canonical_of(m_committed_own));
		m_embedded->pending_cache_generation = m_generation;
	}
	return *m_embedded->pending_cache;
}

void edt::data_document::commit_to_own()
{
	m_committed_own = m_own;
	m_dirty.reset();
	m_pending.reset();
	if (m_embedded) {
		m_embedded->pending_cache.reset();
	}
}

edt::open_result edt::data_document::reload()
{
	if (!m_open) {
		return open_result::failure("the document is not open");
	}
	if (m_embedded) {
		if (!m_embedded->reread) {
			return open_result::failure("the value belongs to the document that holds it: nothing to read again");
		}
		std::string why;
		std::optional<json::object> held = m_embedded->reread(why);
		if (!held) {
			return open_result::failure(why.empty() ? std::format("'{}' is no longer in the document that holds it", m_title) : why);
		}
		embedded_value again{ std::move(*held), m_title, std::move(m_embedded->sink), std::move(m_embedded->reread), std::move(m_embedded->stale) };
		const open_result reopened = open_embedded(std::move(again));
		if (reopened.opened) announce();
		return reopened;
	}
	loaded state;
	if (open_result result = load(m_source, state); !result.opened) {
		return result;
	}
	apply(m_source, std::move(state));
	announce();
	return open_result::ok();
}

void edt::data_document::raise_conflict()
{
	if (!m_open || m_embedded) return;
	const std::string on_disk = std::exchange(m_version, std::string(disk_state::unknown_version));
	m_disk.flag(on_disk);
	announce();
}

edt::save_result edt::data_document::save_over()
{
	return write(true);
}

edt::data_document::~data_document()
{
	unwatch_files();
}

void edt::data_document::watch_files()
{
	std::vector<res::tag> wanted;
	if (!m_embedded) wanted.push_back(m_source);
	wanted.insert(wanted.end(), m_parents.begin(), m_parents.end());
	// A re-import that leaves this clip as it was still rewrites the record that names it.
	if (const res::tag record = import_record(); record.is_valid()) wanted.push_back(record);
	sync_watches(wanted);
}

res::tag edt::data_document::import_record() const
{
	if (!m_imported_from.is_valid()) return {};
	return res::tag::make(std::string{ m_imported_from.relative() } + std::string{ res::asset_meta_suffix });
}

void edt::data_document::sync_watches(const std::vector<res::tag>& wanted)
{
	res::resource_system* resources = m_services.writable_resources();
	if (m_watching != resources) {
		unwatch_files();
		m_watching = resources;
	}
	if (!m_watching) {
		return;
	}
	// A watcher registered again would get a newer epoch than a signal that is still waiting for the main thread, and
	// that signal would skip it: only what changed is (un)watched.
	for (auto it = m_watched.begin(); it != m_watched.end();) {
		if (std::ranges::find(wanted, *it) == wanted.end()) {
			m_watching->unwatch(*it, this);
			it = m_watched.erase(it);
		} else {
			++it;
		}
	}
	for (const res::tag& tag : wanted) {
		if (std::ranges::find(m_watched, tag) == m_watched.end()) {
			m_watching->watch(tag, this, [this](const res::tag& changed) { on_changed(changed); });
			m_watched.push_back(tag);
		}
	}
}

void edt::data_document::unwatch_files()
{
	if (m_watching) {
		for (const res::tag& tag : m_watched) {
			m_watching->unwatch(tag, this);
		}
	}
	m_watched.clear();
	m_watching = nullptr;
}

void edt::data_document::announce() const
{
	if (m_events) {
		m_events->document_changed.emit(id(), m_generation);
	}
}

void edt::data_document::on_changed(const res::tag& tag)
{
	if (!m_open) {
		return;
	}
	if (const res::tag record = import_record(); record.is_valid() && tag == record) {
		if (refresh_import()) {
			watch_files();
			++m_generation;
			announce();
		}
		return;
	}
	if (!m_embedded && tag == m_source) {
		json::object on_disk;
		std::string version;
		desc_file_read seen;
		const open_result read = read_file(m_source, on_disk, version, &seen);
		// A project copy of the engine's file has the same bytes and still changes whether the document can be written.
		if (read.opened && version == m_version && seen.top_layer == m_read_only.empty()) {
			m_disk.set_changed(false);
			return;
		}
		// What the outside change is called when the file does not parse: its bytes, or "missing" when it is gone.
		if (!read.opened) version = seen.missing ? std::string{ "missing" } : (seen.version.empty() ? std::string{ "unreadable" } : seen.version);
		if (!is_dirty()) {
			loaded state;
			if (open_result reloaded = load(m_source, state); reloaded.opened) {
				apply(m_source, std::move(state));
				announce();
				return;
			}
		}
		m_disk.flag(version);
		announce();
		return;
	}

	json::object inherited;
	std::vector<res::tag> parents;
	std::vector<json::object> layers;
	const res::tag& chain_origin = m_embedded ? m_embedded->origin : m_source;
	if (open_result chain = resolve_chain(chain_origin, m_own, m_type, inherited, parents, layers); !chain.opened) {
		std::vector<res::tag> wanted;
		if (!m_embedded) wanted.push_back(m_source);
		wanted.insert(wanted.end(), parents.begin(), parents.end());
		sync_watches(wanted);
		if (m_chain_problem != chain.error) {
			m_chain_problem = std::move(chain.error);
			egLOG_WARN("editor", "{} keeps its previous parents: {}", m_embedded ? m_title : std::string{ m_source.view() }, m_chain_problem);
			announce();
		}
		return;
	}
	const bool recovered = !m_chain_problem.empty();
	m_chain_problem.clear();
	if (!recovered && inherited == m_inherited && parents == m_parents && layers == m_parent_layers) {
		if (refresh_shown_chain(false)) {
			++m_generation;
			announce();
		}
		return;
	}
	m_inherited = std::move(inherited);
	m_parents = std::move(parents);
	m_parent_layers = std::move(layers);
	refresh_shown_chain(true);
	if (m_embedded) {
		// What the owner holds means something else over other parents: "unchanged" is judged against that, not against the old base.
		m_embedded->saved_canonical = embedded_canonical_of(m_saved_own);
		m_embedded->dirty_cache.reset();
		m_embedded->pending_cache.reset();
	}
	watch_files();
	++m_generation;
	announce();
}

json::value edt::data_document::shown() const
{
	const desc::type_schema* type_schema = schema();
	const desc::desc_system* descs = m_services.descs();
	if (!type_schema || !descs) {
		return json::object{};
	}
	return schema_ui::compose(*type_schema, descs->schemas(), { &m_shown_inherited, &m_own });
}

json::value edt::data_document::base() const
{
	const desc::type_schema* type_schema = schema();
	const desc::desc_system* descs = m_services.descs();
	if (!type_schema || !descs) {
		return json::object{};
	}
	return schema_ui::compose(*type_schema, descs->schemas(), { &m_shown_inherited }, false);
}

json::value edt::data_document::file_base() const
{
	const desc::type_schema* type_schema = schema();
	const desc::desc_system* descs = m_services.descs();
	if (!type_schema || !descs) {
		return json::object{};
	}
	return schema_ui::compose(*type_schema, descs->schemas(), { &m_inherited }, false);
}

bool edt::data_document::edit(const std::function<bool(json::value&)>& draw)
{
	const desc::type_schema* type_schema = schema();
	const desc::desc_system* descs = m_services.descs();
	if (!m_open || !type_schema || !descs || embedded_unreadable() || !m_read_only.empty()) {
		return false;
	}
	// Shown over the open parents, kept against the files: a value equal to a parent's unsaved edit stays own (#1574).
	if (!schema_ui::edit_component(*type_schema, descs->schemas(), &m_shown_inherited, m_own, draw, &m_inherited)) {
		return false;
	}
	++m_generation;
	return true;
}

bool edt::data_document::set_own_list(std::string_view key, json::array value)
{
	if (!m_open || m_embedded || !m_read_only.empty() || m_own.contains("__parent") || value.empty()) {
		return false;
	}
	json::value wanted(std::move(value));
	if (const json::value* held = m_own.if_contains(key); held && desc::json_equal(*held, wanted, desc::float_relative_tolerance)) {
		return false;
	}
	m_own[key] = std::move(wanted);
	++m_generation;
	return true;
}

bool edt::data_document::edit_as(const cmd::origin& origin, std::string label, const std::function<bool(json::value&)>& draw)
{
	commit_pending();
	if (!edit(draw)) return false;
	record_change(m_committed_own, m_own, std::move(label), origin);
	commit_to_own();
	return true;
}

std::uint64_t edt::data_document::begin_group(std::string label, const cmd::origin& origin)
{
	commit_pending();
	return m_history.begin_group(std::move(label), origin);
}

edt::rollback_result edt::data_document::rollback_group(std::uint64_t group, const state_problems& problems)
{
	commit_pending();
	rollback_result result;
	if (!m_open) return result;
	m_rollback_problems = problems ? &problems : nullptr;
	try {
		m_history.rollback_group(group, result, {});
		m_history_problem.clear();
	} catch (const restore_refused&) {
		m_history.clear();
		m_history_state = m_own;
		report_refused("rollback");
		result.failed = true;
	}
	m_rollback_problems = nullptr;
	commit_to_own();
	if (result.rolled_back > 0) announce();
	return result;
}

bool edt::data_document::edit_marked(const std::function<bool(json::value&, const schema_ui::field_origin&)>& draw)
{
	const desc::type_schema* type_schema = schema();
	const desc::desc_system* descs = m_services.descs();
	if (!m_open || !type_schema || !descs || embedded_unreadable()) {
		return false;
	}
	std::vector<schema_ui::parent_layer> layers;
	layers.reserve(m_shown_layers.size());
	for (std::size_t i = 0; i < m_shown_layers.size() && i < m_shown_parents.size(); ++i) {
		layers.push_back({ std::string{ m_shown_parents[i].view() }, &m_shown_layers[i] });
	}
	const auto draw_then_record_before_resets = [&](json::value& shown, const schema_ui::field_origin& origin) {
		const bool drawn = draw(shown, origin);
		// A Reset is its own record: an edit still pending (the own data is not touched by this call yet) is recorded first,
		// so undoing the Reset keeps what was typed before it.
		if (!origin.requests.resets.empty()) commit_pending();
		return drawn;
	};
	// A read-only document is still drawn: what the widgets change goes into a copy that is thrown away.
	json::object discarded;
	if (!m_read_only.empty()) discarded = m_own;
	if (!schema_ui::edit_component_marked(*type_schema, descs->schemas(), &m_shown_inherited, m_read_only.empty() ? m_own : discarded, std::string{},
			layers, draw_then_record_before_resets, &m_inherited) || !m_read_only.empty()) {
		return false;
	}
	++m_generation;
	return true;
}

bool edt::data_document::restore_own(json::object own)
{
	if (!m_read_only.empty()) {
		return false;
	}
	if (m_embedded) {
		// A save writes the header in the canonical form (`__parent` a path string, `__version` current): a snapshot from before it is
		// taken as the same value when it means the same type and parent file, and gets the header the document has now.
		const auto parent_path = [](const json::object& value) -> std::optional<std::string> {
			const json::value* field = value.if_contains("__parent");
			if (!field) return std::nullopt;
			const auto read = res::reference_from_json(*field);
			return read ? std::optional<std::string>{ std::string{ read->path.view() } } : std::nullopt;
		};
		const json::value* type = own.if_contains("__type");
		const json::value* current_type = m_own.if_contains("__type");
		if (!type || !current_type || !(*type == *current_type) || parent_path(own) != parent_path(m_own)) {
			return false;
		}
		for (const std::string_view key : { "__version", "__parent" }) {
			own.erase(key);
			if (const json::value* kept = m_own.if_contains(key)) own[key] = *kept;
		}
		if (!desc::same_json(own, m_own)) {
			m_own = std::move(own);
			++m_generation;
		}
		return true;
	}
	for (const std::string_view key : { "__type", "__parent" }) {
		const json::value* current = m_own.if_contains(key);
		const json::value* wanted = own.if_contains(key);
		if ((current == nullptr) != (wanted == nullptr) || (current && !(*current == *wanted))) {
			return false;
		}
	}
	if (!desc::same_json(own, m_own)) {
		m_own = std::move(own);
		++m_generation;
	}
	return true;
}

void edt::data_document::commit_pending()
{
	if (!has_pending_edit()) {
		if (m_embedded) commit_to_own();
		return;
	}
	follow_pending();
	record_change(m_committed_own, m_own);
	commit_to_own();
}

void edt::data_document::commit_pending(std::string label)
{
	if (!has_pending_edit()) {
		if (m_embedded) commit_to_own();
		return;
	}
	follow_pending();
	record_change(m_committed_own, m_own, std::move(label));
	commit_to_own();
}

void edt::data_document::follow_pending()
{
	const desc::type_schema* type_schema = schema();
	const desc::desc_system* descs = m_services.descs();
	if (!m_follower || !type_schema || !descs) {
		return;
	}
	const json::value before = schema_ui::compose(*type_schema, descs->schemas(), { &m_shown_inherited, &m_committed_own });
	edit([&](json::value& shown) { return m_follower(before, shown); });
}

void edt::data_document::record_change(const json::object& before, const json::object& after, std::string label,
	const cmd::origin& origin)
{
	std::vector<std::string> pointers;
	collect_changes({}, before, after, pointers);
	if (label.empty()) {
		label = edit_label(pointers);
	}
	auto change = std::make_unique<data_change>(*this, before, after, std::move(pointers));
	const history_record* top = m_history.next_undo();
	data_change* previous = top ? dynamic_cast<data_change*>(top->changes.back().get()) : nullptr;
	data_change::join(previous, *change, m_history_state, before);
	m_history_state = after;
	m_history_problem.clear();
	m_history.record(std::move(label), origin, std::move(change));
}

void edt::data_document::put_history_state(json::object state)
{
	json::object own = state;
	// A save may have given `own` its guid after the state was recorded: it stays.
	if (const json::value* guid = m_own.if_contains("__guid")) own["__guid"] = *guid;
	if (!restore_own(std::move(own))) {
		throw restore_refused{};
	}
	m_history_state = std::move(state);
}

void edt::data_document::report_refused(std::string_view step)
{
	m_history_problem = std::format("The last {} could not be applied to the document as it is now; that history entry was removed.", step);
	egLOG_WARN("editor", "{}: {}", m_embedded ? m_title : std::string{ m_source.view() }, m_history_problem);
}

bool edt::data_document::undo()
{
	commit_pending();
	if (!m_open) {
		return false;
	}
	try {
		if (!m_history.undo()) {
			return false;
		}
		m_history_problem.clear();
	} catch (const restore_refused&) {
		m_history.discard_next_undo();
		report_refused("undo");
		return false;
	}
	commit_to_own();
	announce();
	return true;
}

bool edt::data_document::redo()
{
	commit_pending();
	if (!m_open) {
		return false;
	}
	try {
		if (!m_history.redo()) {
			return false;
		}
		m_history_problem.clear();
	} catch (const restore_refused&) {
		m_history.discard_next_redo();
		report_refused("redo");
		return false;
	}
	commit_to_own();
	announce();
	return true;
}

std::optional<edt::history_entry> edt::data_document::next_undo_entry() const
{
	if (has_pending_edit()) {
		std::vector<std::string> pointers;
		collect_changes({}, m_committed_own, m_own, pointers);
		return history_entry{ edit_label(pointers), cmd::origin::ui() };
	}
	const history_record* record = m_open ? m_history.next_undo() : nullptr;
	return record ? std::optional<history_entry>{ history_entry{ record->label, record->origin } } : std::nullopt;
}

std::optional<edt::history_entry> edt::data_document::next_redo_entry() const
{
	if (has_pending_edit()) {
		return std::nullopt;
	}
	const history_record* record = m_open ? m_history.next_redo() : nullptr;
	return record ? std::optional<history_entry>{ history_entry{ record->label, record->origin } } : std::nullopt;
}

edt::save_result edt::data_document::save()
{
	return write(false);
}

edt::save_result edt::data_document::write(bool over)
{
	const save_result result = write_checked(over);
	// The yes of the person is for this one save: a failure (the file changed, a validation, the disk) asks again next time.
	if (!result.saved) {
		m_version_confirmed = false;
	}
	return result;
}

edt::data_document::save_form edt::data_document::save_bytes(const json::object& on_disk) const
{
	save_form out;
	if (m_embedded) {
		out.error = "an embedded value is saved into the document that holds it, not as a file";
		return out;
	}
	desc::desc_system* descs = m_services.descs();
	res::resource_system* reader = m_services.resources();
	if (!descs || !reader) {
		out.error = "the project resources are not available";
		return out;
	}
	out.content = json::value(m_own);
	// A person's rule: a reference whose file moved is the one write_references below repairs.
	const desc_tree_check checked = validate_desc_tree(*descs, out.content, m_source.view(), reader, reference_rule::person);
	for (const res::diagnostic& item : checked.problems) {
		if (item.severity == res::diagnostic_severity::error) {
			out.error = std::format("{}: {}", where(m_source, item.json_path), item.reason);
			return out;
		}
	}
	descs->stamp_tree(out.content);
	// The document holds what the file had, but a value typed in again is a path: the guid the file had for it is kept.
	const json::value replaced(on_disk);
	descs->write_references(out.content, on_disk.empty() ? nullptr : &replaced);
	if (const std::optional<std::string> pointer = res::first_non_finite(out.content)) {
		out.error = std::format("{}: not a finite number (NaN and infinity are never written to a desc)", where(m_source, *pointer));
		return out;
	}
	out.bytes = descs->serialize_to_bytes(out.content);
	return out;
}

edt::data_document::save_form edt::data_document::save_bytes() const
{
	json::object on_disk;
	std::string version;
	// A file that cannot be read keeps no guid: the same as a save over a file that is gone.
	(void)read_file(m_source, on_disk, version);
	return save_bytes(on_disk);
}

edt::autosave_snapshot edt::data_document::autosave_capture() const
{
	autosave_snapshot out;
	if (!m_open) {
		out.error = "the document is not open";
		return out;
	}
	save_form form = save_bytes();
	out.bytes = std::move(form.bytes);
	out.error = std::move(form.error);
	out.file_version = m_version;
	return out;
}

edt::save_result edt::data_document::write_checked(bool over)
{
	if (!m_open) {
		return save_result::failure("the document is not open");
	}
	if (!m_read_only.empty()) {
		return save_result::failure(std::format("{}: nothing was written", m_read_only));
	}
	commit_pending();
	if (m_embedded) {
		if (over) {
			return save_result::failure("an embedded value has no file to overwrite");
		}
		// Nothing edited: the value stays in its owner as it is, whatever state its parent is in.
		if (!is_dirty()) {
			return save_result::ok();
		}
		if (embedded_unreadable()) {
			return save_result::failure(std::format("'{}': {}: nothing was written", m_title, m_chain_problem));
		}
		if (!m_embedded->sink) {
			return save_result::failure(std::format("'{}' has no owner to write it into", m_title));
		}
		embedded_form form = embedded_canonical();
		if (!form.error.empty()) {
			return save_result::failure(form.error);
		}
		if (const save_result written = m_embedded->sink(m_embedded->owner_value, form.value); !written.saved) {
			return written;
		}
		m_embedded->owner_value = form.value;
		m_embedded->saved_canonical = form.value;
		m_embedded->dirty_cache.reset();
		m_own = std::move(form.value);
		m_saved_own = m_own;
		commit_to_own();
		m_history.mark_saved();
		++m_generation;
		return save_result::ok();
	}
	// An overwrite writes the document even when it has no edits: the file on disk is what the person chose to replace.
	if (!over && !is_dirty() && !migrated()) {
		return save_result::ok();
	}
	if (const std::optional<std::string> why = write_gate::blocker(m_files)) {
		return save_result::failure(*why);
	}
	if (!over && m_disk.changed()) {
		return save_result::failure(std::format("{} changed on disk since it was opened: nothing was written", where(m_source)));
	}
	desc::desc_system* descs = m_services.descs();
	res::resource_system* reader = m_services.resources();
	res::resource_system* writer = m_services.writable_resources();
	if (!descs || !reader || !writer) {
		return save_result::failure("the project resources are not available");
	}

	json::object on_disk;
	std::string disk_version;
	desc_file_read checks;
	if (open_result read = read_file(m_source, on_disk, disk_version, &checks); !read.opened) {
		// An overwrite goes on over a file that is gone or no longer parses, as long as the path itself is fine: there is no
		// version to compare, and that is the very thing the person chose to replace.
		if (!over || !checks.located) {
			return save_result::failure(std::format("{} cannot be checked before it is written: {}", where(m_source), read.error));
		}
	}
	if (!checks.top_layer) {
		return save_result::failure(std::format("{} belongs to a lower layer (the engine or a package), not to the project's own res/: nothing was written", where(m_source)));
	}
	if (checks.in_open_level) {
		return save_result::failure(std::format("{} belongs to the open level now: nothing was written", where(m_source)));
	}
	if (!over && disk_version != m_version) {
		// The watcher may not have said so yet (its signal waits for the main thread): the file is known to differ now.
		m_disk.flag(disk_version);
		return save_result::failure(std::format("{} changed on disk since it was opened: nothing was written", where(m_source)));
	}

	// After the checks of the file on disk: a conflict is asked about first, the version second.
	if (needs_version_confirmation()) {
		return save_result::failure(std::format("{} is version {} and would be written as version {}: it needs a yes first, nothing was written",
			where(m_source), m_file_version, m_current_version));
	}

	save_form form = save_bytes(on_disk);
	if (!form.error.empty()) {
		return save_result::failure(form.error);
	}
	const std::vector<std::byte>& bytes = form.bytes;
	const std::size_t limit = document_size_limit(m_source.view());
	if (bytes.size() > limit) {
		return save_result::failure(std::format("{} would be {} bytes: a data document holds at most {}", where(m_source), bytes.size(), limit));
	}
	if (!writer->store_sync(m_source, bytes)) {
		return save_result::failure(std::format("{} could not be written", where(m_source)));
	}
	writer->signal_changed(m_source);
	if (m_file_version < m_current_version) {
		egLOG_WARN("Editor/Save", "{}", version_upgrade_text(m_source.view(), m_file_version, m_current_version));
	}

	m_own = std::move(form.content.as_object());
	m_saved_own = m_own;
	commit_to_own();
	m_history.mark_saved();
	m_version = code_version_of(bytes);
	m_disk.clear();
	m_file_version = m_current_version;
	m_nested_outdated = false;
	m_migration_notes.clear();
	m_version_confirmed = false;
	return save_result::ok();
}
