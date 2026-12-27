#pragma once
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace edt
{
	// What an edit changed of a JSON object (#1988): only the subtrees that differ, so a record of an edit costs what
	// was edited and not the whole document. A step under an array names an element by its index, so it keeps the length
	// of every array on its path and does not hold for a value where one differs. Applying it brings the object back byte for byte, the order of keys
	// included. A "__guid" of the root is left alone: a save may add it, and it is no edit.
	class json_change
	{
	public:
		static json_change between(const boost::json::object& before, const boost::json::object& after);

		bool empty() const { return m_steps.empty(); }
		// The numbers, strings, bools and nulls the change keeps of both sides, its paths not counted.
		std::size_t held_values() const;
		// Takes `value` to the state after the edit (`forward`) or before it. False, and `value` is partly changed, when
		// a place the edit changed is not there any more: apply it to a copy.
		bool apply(boost::json::object& value, bool forward) const;
		// Whether every place the edit changed still holds what apply(value, !forward) left there.
		bool holds(const boost::json::object& value, bool forward) const;
		// apply() of those steps only that hold (and, with `only`, are marked there): a change of several independent places
		// (what a save rewrote) is moved where it still can be. Answers which steps were applied.
		std::vector<bool> apply_held(boost::json::object& value, bool forward, const std::vector<bool>* only = nullptr) const;

	private:
		using token = std::variant<std::string, std::size_t>;

		struct member
		{
			std::string key;
			std::optional<boost::json::value> before;
			std::optional<boost::json::value> after;
		};
		// An object that gained, lost or reordered keys. A key both sides have changes in a step of its own.
		struct keys_step
		{
			std::vector<std::string> before;
			std::vector<std::string> after;
			std::vector<member> members;
		};
		// A stretch of an array: what lies between the unchanged head and tail, or one of the changed stretches of an array
		// that kept its length.
		struct splice_step
		{
			std::size_t start = 0;
			std::size_t size_before = 0;
			std::size_t size_after = 0;
			boost::json::array before;
			boost::json::array after;
		};
		struct value_step
		{
			boost::json::value before;
			boost::json::value after;
		};
		struct step
		{
			std::vector<token> path;
			// The length of each array the path goes through, outermost first: the same before and after the edit.
			std::vector<std::size_t> lengths;
			std::variant<keys_step, splice_step, value_step> change;
		};

		static bool apply_step(boost::json::value& root, const step& step, bool forward);
		static bool step_holds(const boost::json::object& value, const step& step, bool forward);
		step& add_step(const std::vector<token>& path);
		// The changed stretches of an array of numbers or strings that kept its length, a splice each.
		void add_stretches(const std::vector<token>& path, const boost::json::array& was, const boost::json::array& now);
		void collect(std::vector<token>& path, const boost::json::value& before, const boost::json::value& after);
		void collect(std::vector<token>& path, const boost::json::object& before, const boost::json::object& after);

		std::vector<step> m_steps;
		// The lengths of the arrays of the path being collected.
		std::vector<std::size_t> m_lengths;
	};
}
