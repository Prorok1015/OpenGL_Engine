#include <snk/game/gs_player_bindings.h>
#include <snk/game/gs_input_actions.h>

gs::player_bindings::player_bindings(input_actions& actions)
	: m_actions(actions)
{
}

gs::player_bindings::~player_bindings() = default;

std::shared_ptr<const inp::action_map> gs::player_bindings::map() const
{
	return m_actions.map();
}

std::shared_ptr<const inp::action_map> gs::player_bindings::project_map() const
{
	return m_actions.project_map();
}

inp::rebind_result gs::player_bindings::rebind(std::string_view action, std::size_t slot, inp::action_binding binding,
	bool allow_conflict)
{
	return m_actions.rebind(action, slot, binding, allow_conflict).result;
}

inp::rebind_result gs::player_bindings::remove(std::string_view action, std::size_t slot)
{
	return m_actions.remove_binding(action, slot).result;
}

bool gs::player_bindings::reset(std::string_view action)
{
	return m_actions.reset_binding(action);
}

void gs::player_bindings::reset_all()
{
	m_actions.reset_all_bindings();
}

const std::vector<inp::binding_conflict>& gs::player_bindings::conflicts() const
{
	return m_actions.conflicts();
}

std::uint64_t gs::player_bindings::revision() const
{
	return m_actions.revision();
}

bool gs::player_bindings::saved() const
{
	return m_actions.user_file_saved();
}
