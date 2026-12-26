#include <boost/test/unit_test.hpp>
#include <entt/entt.hpp>
#include <snk/scene/scn_model.h>
#include <glm/glm.hpp>
#include <vector>

namespace {

// Helper: build a simple skeleton hierarchy in registry
//   skeleton_root (skeleton_component, bone_matrices_component)
//     bone0 (bone_component index=0, parent_component -> skeleton_root)
//     bone1 (bone_component index=1, parent_component -> skeleton_root)
//       bone2 (bone_component index=2, parent_component -> bone1)
struct test_skeleton {
	entt::entity root;
	entt::entity bone0;
	entt::entity bone1;
	entt::entity bone2;
};

test_skeleton build_test_skeleton(entt::registry& reg, int bone_count = 3)
{
	test_skeleton s;
	s.root = reg.create();
	reg.emplace<scn::skeleton_component>(s.root, scn::skeleton_component{ .bone_count = bone_count });
	reg.emplace<scn::bone_matrices_component>(s.root, scn::bone_matrices_component{ .matrices = std::vector<glm::mat4>(bone_count, glm::mat4(1.0f)) });

	s.bone0 = reg.create();
	reg.emplace<scn::bone_component>(s.bone0, scn::bone_component{ .index = 0 });
	reg.emplace<scn::parent_component>(s.bone0, scn::parent_component{ s.root });

	s.bone1 = reg.create();
	reg.emplace<scn::bone_component>(s.bone1, scn::bone_component{ .index = 1 });
	reg.emplace<scn::parent_component>(s.bone1, scn::parent_component{ s.root });

	s.bone2 = reg.create();
	reg.emplace<scn::bone_component>(s.bone2, scn::bone_component{ .index = 2 });
	reg.emplace<scn::parent_component>(s.bone2, scn::parent_component{ s.bone1 });

	return s;
}

} // anonymous namespace

// ============================================================================
// Skeleton & Bone Matrices
// ============================================================================

BOOST_AUTO_TEST_SUITE(SkeletonBoneMatricesTests)

BOOST_AUTO_TEST_CASE(BoneMatricesOnSkeletonRoot)
{
	entt::registry reg;
	auto s = build_test_skeleton(reg);

	BOOST_CHECK(reg.all_of<scn::skeleton_component>(s.root));
	BOOST_CHECK(reg.all_of<scn::bone_matrices_component>(s.root));
	BOOST_CHECK(!reg.all_of<scn::bone_matrices_component>(s.bone0));
	BOOST_CHECK(!reg.all_of<scn::bone_matrices_component>(s.bone1));
	BOOST_CHECK(!reg.all_of<scn::bone_matrices_component>(s.bone2));
}

BOOST_AUTO_TEST_CASE(MultipleMeshesShareBoneMatrices)
{
	entt::registry reg;
	auto s = build_test_skeleton(reg);

	// Two mesh entities referencing the same skeleton root
	auto mesh0 = reg.create();
	reg.emplace<scn::skinning_component>(mesh0, scn::skinning_component{ .skeleton_entity = s.root });
	reg.emplace<scn::parent_component>(mesh0, scn::parent_component{ s.root });

	auto mesh1 = reg.create();
	reg.emplace<scn::skinning_component>(mesh1, scn::skinning_component{ .skeleton_entity = s.root });
	reg.emplace<scn::parent_component>(mesh1, scn::parent_component{ s.root });

	// Both point to the same skeleton root
	auto& skin0 = reg.get<scn::skinning_component>(mesh0);
	auto& skin1 = reg.get<scn::skinning_component>(mesh1);
	BOOST_CHECK(skin0.skeleton_entity == skin1.skeleton_entity);

	// Only one bone_matrices_component exists (on root)
	auto& matrices = reg.get<scn::bone_matrices_component>(s.root);
	BOOST_CHECK_EQUAL(matrices.matrices.size(), 3u);
}

BOOST_AUTO_TEST_CASE(BoneMatricesCorrectSize)
{
	entt::registry reg;
	constexpr int bone_count = 64;
	auto root = reg.create();
	reg.emplace<scn::skeleton_component>(root, scn::skeleton_component{ .bone_count = bone_count });
	reg.emplace<scn::bone_matrices_component>(root, scn::bone_matrices_component{ .matrices = std::vector<glm::mat4>(bone_count, glm::mat4(1.0f)) });

	auto& matrices = reg.get<scn::bone_matrices_component>(root);
	BOOST_CHECK_EQUAL(static_cast<int>(matrices.matrices.size()), bone_count);
}

BOOST_AUTO_TEST_SUITE_END()
