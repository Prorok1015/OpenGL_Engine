#include <boost/test/unit_test.hpp>
#include <snk/scene/scn_model.h>
#include <entt/entt.hpp>

#include <string>

namespace
{
	struct node_tree
	{
		entt::registry reg;

		entt::entity node(entt::entity parent, std::string name)
		{
			const entt::entity made = reg.create();
			reg.emplace<scn::name_component>(made).name = std::move(name);
			if (parent != entt::null) {
				reg.emplace<scn::parent_component>(made, parent);
				reg.get_or_emplace<scn::children_component>(parent).children.push_back(made);
			}
			return made;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(SceneFindNodeTests, node_tree)

BOOST_AUTO_TEST_CASE(TheFirstOfANameIsTheOneMetDepthFirst_ChildrenInTheirOrder)
{
	const entt::entity top = node(entt::null, "top");
	const entt::entity a = node(top, "a");
	const entt::entity b = node(top, "twin");
	const entt::entity deep = node(a, "twin");
	const entt::entity late = node(b, "late");

	BOOST_TEST((scn::find_node(reg, top, "twin") == deep));
	BOOST_TEST((scn::find_node(reg, top, "late") == late));
	BOOST_TEST((scn::find_node(reg, b, "twin") == entt::entity{ entt::null }));
	BOOST_TEST((scn::find_node(reg, top, "top") == entt::entity{ entt::null }));
	reg.destroy(deep);
	BOOST_TEST((scn::find_node(reg, top, "twin") == b));
}

// Past the depth the walk recurses to, the order stays.
BOOST_AUTO_TEST_CASE(AChainDeeperThanTheRecursionIsStillSearchedDepthFirst)
{
	const entt::entity top = node(entt::null, "top");
	entt::entity at = top;
	for (int i = 0; i < 1000; ++i) at = node(at, "link");
	const entt::entity bottom = node(at, "goal");
	node(top, "goal");

	BOOST_TEST((scn::find_node(reg, top, "goal") == bottom));
}

BOOST_AUTO_TEST_CASE(AListThatIsNoTreeEndsTheSearch)
{
	const entt::entity top = node(entt::null, "top");
	const entt::entity child = node(top, "child");
	reg.emplace<scn::children_component>(child).children.push_back(top);

	BOOST_TEST((scn::find_node(reg, top, "absent") == entt::entity{ entt::null }));
}

BOOST_AUTO_TEST_SUITE_END()
