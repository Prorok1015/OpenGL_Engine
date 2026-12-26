#pragma once
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_registration.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace edt
{
	class data_document;
	class document_manager;
	using data_document_problems = std::function<std::vector<std::string>(const boost::json::object& value)>;

	// agent.session.begin/checkpoint/end/rollback/get (A5, #291; AI_INTEGRATION.md §3.4): the edits an agent makes in a
	// session go into history groups of its own, so the session is one undo record per step and can be rolled back
	// whole, up to the first edit someone else (a person, another session) made to the same node after it. One session
	// per agent origin (an MCP session id; "test" for tests): any other caller is refused. A boundary of the history (a
	// level loaded, a world added) ends them all. Edits of data documents made through edit_document belong to the
	// session too: each document has groups in its own history, rolled back one document at a time.
	class agent_sessions
	{
	public:
		explicit agent_sessions(document_manager& documents) : m_documents(documents) {}
		agent_sessions(const agent_sessions&) = delete;
		agent_sessions& operator=(const agent_sessions&) = delete;

		[[nodiscard]] std::vector<registration> register_commands(cmd::command_registry& commands);

		// The MCP session went away: its open session ends as with agent.session.end (nothing is rolled back).
		void session_closed(const std::string& session_id);

		// Runs `edit`, an edit of `document` recorded as `from`'s; with a session of the caller open it goes into the
		// session's group of that document. Returns what `edit` returned. `problems` judges the document's values for the
		// rollback (data_document::state_problems).
		// A document with several references can give a false conflict or an incoherent rollback (see the issue for it):
		// only clips come here now.
		bool edit_document(data_document& document, const cmd::origin& from, const std::function<bool()>& edit,
			data_document_problems problems = {});
		// A document a rollback must leave alone for now (a person is in the middle of an edit of it).
		void set_document_busy(std::function<bool(const data_document&)> busy) { m_document_busy = std::move(busy); }

	private:
		// The edits one step of the session made to one document.
		struct document_step
		{
			std::uint64_t document = 0;
			std::uint64_t group = 0;
			std::uint64_t loads = 0;
			std::size_t edits = 0;
			std::string source;
			data_document_problems problems;
		};

		struct session
		{
			std::string label;
			// One group per step (checkpoint), oldest first; the last one is open.
			std::vector<std::uint64_t> groups;
			// Oldest first.
			std::vector<document_step> documents;
		};

		cmd::result begin(const cmd::call& call);
		cmd::result checkpoint(const cmd::call& call);
		cmd::result end(const cmd::call& call);
		cmd::result rollback(const cmd::call& call);
		cmd::result get(const cmd::call& call);

		// The open session of the caller, null when there is none (or the history forgot its group).
		session* find(const cmd::origin& from);
		void end_session(const std::string& key, const cmd::origin& from);
		data_document* find_document(std::uint64_t id);
		void close_document_groups(const session& from);
		// Rolls the documents' steps back, newest first; a step that could not be stays in the session. Sets `blocked`
		// when one of them is worth another try.
		boost::json::array rollback_documents(session& from, bool& blocked);

		document_manager& m_documents;
		std::map<std::string, session> m_sessions;
		std::function<bool(const data_document&)> m_document_busy;
	};
}
