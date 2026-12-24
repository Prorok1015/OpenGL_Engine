#include <boost/test/unit_test.hpp>
#include "edt_document_history.h"
#include "edt_history_memory.h"
#include "edt_mesh_history.h"
#include "edt_mesh_model.h"
#include <snk/command/cmd_types.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// #1816: what the undo histories hold, for the memory report.

namespace
{
	class other_change final : public edt::history_change
	{
	public:
		void undo() override {}
		void redo() override {}
		const std::vector<std::string>& keys() const override { return m_keys; }

	private:
		std::vector<std::string> m_keys;
	};

	struct mesh_target final : edt::mesh_history_target
	{
		edt::mesh::poly_mesh& history_mesh() override { return mesh; }
		void history_replace(const edt::mesh::poly_mesh& replaced, const std::optional<edt::mesh::shape_params>&) override { mesh = replaced; }
		void history_applied(const edt::mesh::mesh_selection&) override {}

		edt::mesh::poly_mesh mesh;
	};

	edt::mesh::poly_mesh triangles(int count)
	{
		edt::mesh::poly_mesh mesh;
		for (int i = 0; i < count; ++i) {
			const auto x = static_cast<float>(i);
			const auto a = mesh.add_vertex({ x, 0.f, 0.f });
			const auto b = mesh.add_vertex({ x, 1.f, 0.f });
			const auto c = mesh.add_vertex({ x, 0.f, 1.f });
			mesh.add_face({ { a, {} }, { b, {} }, { c, {} } });
		}
		return mesh;
	}

	std::unique_ptr<edt::mesh_snapshot_change> snapshot(mesh_target& target, int before, int after)
	{
		return std::make_unique<edt::mesh_snapshot_change>(target, triangles(before), std::nullopt, triangles(after), std::nullopt,
			edt::mesh::mesh_selection{}, edt::mesh::mesh_selection{});
	}
}

BOOST_AUTO_TEST_SUITE(EdtHistoryMemory)

BOOST_AUTO_TEST_CASE(Edits_AreCounted_AndMeshSnapshotsHaveBytes)
{
	mesh_target target;
	edt::document_history history;
	edt::history_memory empty;
	edt::count_history(history, empty);
	BOOST_TEST(empty.edits == 0u);
	BOOST_TEST(empty.mesh_bytes == 0u);

	history.record("one", cmd::origin::test(), std::make_unique<other_change>());
	history.record("two", cmd::origin::test(), std::make_unique<other_change>());
	auto kept = snapshot(target, 1, 3);
	const std::uint64_t bytes = kept->bytes();
	history.record("mesh", cmd::origin::test(), std::move(kept));

	edt::history_memory counted;
	edt::count_history(history, counted);
	BOOST_TEST(counted.edits == 2u);
	BOOST_TEST(counted.mesh_snapshots == 1u);
	BOOST_TEST(counted.mesh_bytes == bytes);
	// An undone edit is kept for its redo.
	BOOST_TEST(history.undo());
	edt::history_memory undone;
	edt::count_history(history, undone);
	BOOST_TEST(undone.mesh_bytes == bytes);
}

BOOST_AUTO_TEST_CASE(TheBytesOfASnapshot_GrowWithBothMeshes)
{
	mesh_target target;
	const std::uint64_t one = snapshot(target, 1, 0)->bytes();
	BOOST_TEST(one > 0u);
	BOOST_TEST(snapshot(target, 0, 0)->bytes() == 0u);
	BOOST_TEST(snapshot(target, 0, 1)->bytes() == one);
	BOOST_TEST(snapshot(target, 2, 5)->bytes() == one * 7);
}

BOOST_AUTO_TEST_SUITE_END()
