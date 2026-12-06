#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/model_codec/res_asset_id.h>
#include <snk/resource/res_asset_index.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_reference_cycle.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

// #958: the references between resources that would keep each other loaded for good, on a resource type that does
// nothing else. Each line of a file is "field <tag>" (a handle the resource holds, asked for while it deserializes)
// or "parent <tag>" (a dependency it waits for and holds, as a desc holds its '__parent').

namespace {

struct linked_resource : res::text_resource
{
	using res::text_resource::text_resource;

	std::vector<res::res_handle<linked_resource>> fields;
	std::vector<std::shared_ptr<linked_resource>> parents;
	std::vector<std::string> refused;
};

std::vector<std::pair<std::string, res::tag>> lines_of(const std::vector<std::byte>& raw)
{
	std::istringstream text(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()));
	std::vector<std::pair<std::string, res::tag>> out;
	std::string kind;
	std::string target;
	while (text >> kind >> target) {
		out.emplace_back(kind, res::tag{ target });
	}
	return out;
}

struct linked_adapter : core::res::adapter_interface
{
	static inline auto INFO = res::adapter_info::make<linked_resource>();
	static inline res::resource_system* system = nullptr;

	std::vector<res::res_dep> collect_dependencies(const res::tag&, const std::vector<std::byte>& raw) const override
	{
		std::vector<res::res_dep> out;
		for (const auto& [kind, target] : lines_of(raw)) {
			if (kind != "parent") continue;
			out.push_back(res::make_dep<linked_resource>(target));
			out.back().json_path = "/__parent";
		}
		return out;
	}

	std::shared_ptr<res::resource_entry> deserialize(const res::tag& tag, const std::vector<std::byte>& raw,
		const res::res_deps& deps) const override
	{
		auto out = std::make_shared<linked_resource>(tag, raw);
		for (const auto& [kind, target] : lines_of(raw)) {
			if (kind == "parent") {
				out->parents.push_back(deps.get<linked_resource>(target));
			} else if (std::string why = system->reference_cycle(target); !why.empty()) {
				res::report_load_warning(res::diagnostic_kind::cycle, "/field", why);
				out->refused.push_back(std::move(why));
			} else {
				out->fields.push_back(system->require<linked_resource>(target));
			}
		}
		return out;
	}

	std::vector<std::byte> serialize(const res::tag&, const std::shared_ptr<res::resource_entry>&) const override
	{
		return {};
	}
};

// The same file read as another type: a second block of its cache node.
struct shadow_resource : res::text_resource
{
	using res::text_resource::text_resource;
};

struct shadow_adapter : core::res::adapter_interface
{
	static inline auto INFO = res::adapter_info::make<shadow_resource>();

	std::shared_ptr<res::resource_entry> deserialize(const res::tag& tag, const std::vector<std::byte>& raw) const override
	{
		return std::make_shared<shadow_resource>(tag, raw);
	}

	std::vector<std::byte> serialize(const res::tag&, const std::shared_ptr<res::resource_entry>&) const override
	{
		return {};
	}
};

class spelling_index : public res::asset_index
{
public:
	std::optional<res::asset_id> id_of(const res::tag& tag) const override
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_ids.find(tag);
		return it == m_ids.end() ? std::nullopt : std::optional{ it->second };
	}

	std::optional<res::tag> path_of(const res::asset_id& id) const override
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_paths.find(id);
		return it == m_paths.end() ? std::nullopt : std::optional{ it->second };
	}

	void put(const res::tag& tag, const res::asset_id& id)
	{
		std::lock_guard lock(m_mutex);
		m_ids[tag] = id;
		m_paths[id] = tag;
	}

	void spell(const res::tag& spelling, const res::asset_id& id)
	{
		std::lock_guard lock(m_mutex);
		m_ids[spelling] = id;
	}

private:
	mutable std::mutex m_mutex;
	std::unordered_map<res::tag, res::asset_id> m_ids;
	std::unordered_map<res::asset_id, res::tag> m_paths;
};

struct linked_fixture : test_util::ram_res_env
{
	linked_fixture()
	{
		rs->registrate_adapter<linked_adapter>(linked_adapter::INFO);
		rs->registrate_adapter<shadow_adapter>(shadow_adapter::INFO);
		linked_adapter::system = rs.get();
	}

	~linked_fixture() { linked_adapter::system = nullptr; }

	res::res_handle<linked_resource> load(const res::tag& tag) { return require_loaded<linked_resource>(tag); }

	static std::size_t refusals(const res::res_handle<linked_resource>& handle)
	{
		const auto resource = handle.get();
		return resource ? resource->refused.size() : 0;
	}
};

std::vector<res::diagnostic> cycles_of(const res::res_handle<linked_resource>& handle)
{
	res::diagnostics_collector collector;
	handle.collect_into(collector);
	std::vector<res::diagnostic> out;
	for (const auto& item : collector.items()) {
		if (item.kind == res::diagnostic_kind::cycle) out.push_back(item);
	}
	return out;
}

std::string round_chain(std::string_view from, std::string_view to)
{
	return std::string(from) + " -> " + std::string(to) + " -> " + std::string(from);
}

}

BOOST_FIXTURE_TEST_SUITE(ResReferenceCycleTests, linked_fixture)

// The cache keys a file with an asset ID by the ID: two spellings of it are one block, so one node of the graph.
BOOST_AUTO_TEST_CASE(ACycleThroughAnotherSpellingOfTheFile_IsTheSameCycle)
{
	const auto index = std::make_shared<spelling_index>();
	rs->set_asset_index(index);
	const auto a = put("a.link", "field memory://t/b.link");
	const auto b = put("b.link", "field memory://t/A_again.link");
	const res::asset_id id_a{ 0x6f1c0b5200004000ull, 0x8000000000000958ull };
	index->put(a, id_a);
	index->spell(tag_of("A_again.link"), id_a);

	std::weak_ptr<linked_resource> watched_a;
	std::weak_ptr<linked_resource> watched_b;
	{
		auto first = load(a);
		auto second = load(b);
		BOOST_REQUIRE(first.is_ready());
		BOOST_REQUIRE(second.is_ready());
		watched_a = first.get();
		watched_b = second.get();
		BOOST_TEST(refusals(first) == 0u);
		BOOST_TEST(refusals(second) == 1u);
	}
	pump();
	BOOST_TEST(watched_a.expired());
	BOOST_TEST(watched_b.expired());
	rs->set_asset_index(nullptr);
}

// #1696: the asset index rebinds a file to its ID between the two loads of a cycle. The cache moves the file's
// block to the ID's node; the graph moves with it, both the entry of the file that loaded (it rebinds the owner) and
// the reference to the one that has not (it rebinds the target), so the second load still sees the cycle.
BOOST_AUTO_TEST_CASE(AFileRebound_BetweenTheTwoLoadsOfACycle_IsStillTheSameCycle)
{
	const auto index = std::make_shared<spelling_index>();
	rs->set_asset_index(index);
	for (const bool rebind_owner : { true, false }) {
		const std::string prefix = rebind_owner ? "ro_" : "rt_";
		const auto a = put(prefix + "a.link", "field memory://t/" + prefix + "b.link");
		const auto b = put(prefix + "b.link", "field memory://t/" + prefix + "a.link");
		const res::asset_id id{ 0x6f1c0b5200004000ull, rebind_owner ? 0x8000000000001696ull : 0x8000000000001697ull };

		std::weak_ptr<linked_resource> watched_a;
		std::weak_ptr<linked_resource> watched_b;
		const std::size_t before = rs->reference_edge_count();
		{
			// Only as far as the first file: it has loaded and asked for the second, which has not started.
			auto first = rs->require<linked_resource>(a);
			for (int step = 0; step < 64 && !first.is_ready(); ++step) {
				if (!tasks.run_one(ds::lane::compute) && !tasks.run_one(ds::lane::io)) {
					tasks.drain_main();
				}
			}
			BOOST_REQUIRE(first.is_ready());
			// Only the first file's reference: the second has not loaded, so the rebind lands between the two.
			BOOST_REQUIRE(rs->reference_edge_count() == before + 1);

			index->put(rebind_owner ? a : b, id);
			rs->apply_asset_batch(rs->delivering_batch(), {});
			pump();

			auto second = rs->require<linked_resource>(b);
			BOOST_REQUIRE(second.is_ready());
			watched_a = first.get();
			watched_b = second.get();
			BOOST_TEST(refusals(first) == 0u);
			BOOST_TEST(refusals(second) == 1u);
		}
		pump();
		BOOST_TEST(watched_a.expired());
		BOOST_TEST(watched_b.expired());
	}
	rs->set_asset_index(nullptr);
}

// A '__parent' link on a cycle: the file that has it fails, whichever loads first, with the same row; the other one
// loads and nothing stays alive.
BOOST_AUTO_TEST_CASE(ACycleThroughAParentLink_FailsTheFileWithTheLink_WhicheverLoadsFirst)
{
	for (const bool child_first : { true, false }) {
		const std::string prefix = child_first ? "c_" : "p_";
		const auto child = put(prefix + "child.link", "parent memory://t/" + prefix + "holder.link");
		const auto holder = put(prefix + "holder.link", "field memory://t/" + prefix + "child.link");

		std::weak_ptr<linked_resource> watched;
		{
			auto earlier = rs->require<linked_resource>(child_first ? child : holder);
			auto later = rs->require<linked_resource>(child_first ? holder : child);
			pump();
			const auto& with_link = child_first ? earlier : later;
			const auto& other = child_first ? later : earlier;
			BOOST_TEST(with_link.has_error());
			BOOST_REQUIRE(other.is_ready());
			watched = other.get();
			BOOST_TEST(refusals(other) == 0u);

			const auto cycles = cycles_of(with_link);
			BOOST_REQUIRE(cycles.size() == 1u);
			BOOST_TEST((cycles[0].severity == res::diagnostic_severity::error));
			BOOST_TEST(cycles[0].resource == child.string());
			BOOST_TEST(cycles[0].json_path == "/__parent");
			BOOST_TEST(cycles[0].reason
				== res::reference_cycle_text(holder.view(), round_chain(child.view(), holder.view())));
		}
		pump();
		BOOST_TEST(watched.expired());
	}
}

// One field closes two cycles, and the first one found runs through a '__parent' link: failing that load leaves the
// other cycle, which is looked for again and refused (#958 review). With more than two files which load fails may
// depend on the order; nothing stays alive in any.
BOOST_AUTO_TEST_CASE(AFieldThatClosesTwoCycles_OneThroughAParentLink_LeavesNothingAlive)
{
	for (const bool b_first : { true, false }) {
		const std::string prefix = b_first ? "bf_" : "cf_";
		const auto file = [&](std::string_view name) { return "memory://t/" + prefix + std::string(name) + ".link"; };
		const std::string to_b = "field " + file("b") + "\n";
		const std::string to_c = "field " + file("c") + "\n";
		const auto a = put(prefix + "a.link", b_first ? to_b + to_c : to_c + to_b);
		const auto b = put(prefix + "b.link", "parent " + file("c"));
		const auto c = put(prefix + "c.link", "field " + file("a"));

		std::vector<std::weak_ptr<linked_resource>> watched;
		{
			auto root = load(a);
			auto middle = rs->require<linked_resource>(b);
			auto closing = rs->require<linked_resource>(c);
			pump();
			BOOST_REQUIRE(root.is_ready());
			BOOST_REQUIRE(closing.is_ready());
			BOOST_TEST(refusals(closing) == 1u);
			for (const auto* handle : { &root, &middle, &closing }) {
				if (handle->is_ready()) watched.push_back(handle->get());
			}
		}
		pump();
		for (const auto& one : watched) {
			BOOST_TEST(one.expired());
		}
	}
}

// The same with the field that closes the second cycle one file further: the reference that is taken after a load on
// the first cycle failed is recorded, so the cycle it closes later is seen.
BOOST_AUTO_TEST_CASE(AReferenceTakenAfterALoadOnACycleFailed_IsRecorded_AndTheNextCycleIsRefused)
{
	const auto a = put("d_a.link", "field memory://t/d_b.link\nfield memory://t/d_d.link");
	put("d_b.link", "parent memory://t/d_c.link");
	put("d_c.link", "field memory://t/d_a.link");
	put("d_d.link", "field memory://t/d_c.link");

	std::vector<std::weak_ptr<linked_resource>> watched;
	{
		auto root = load(a);
		std::vector<res::res_handle<linked_resource>> rest;
		for (const char* name : { "d_b.link", "d_c.link", "d_d.link" }) {
			rest.push_back(rs->require<linked_resource>(tag_of(name)));
		}
		pump();
		BOOST_REQUIRE(root.is_ready());
		watched.push_back(root.get());
		std::size_t refused = 0;
		for (const auto& handle : rest) {
			if (!handle.is_ready()) continue;
			watched.push_back(handle.get());
			refused += refusals(handle);
		}
		BOOST_TEST(refused == 1u);
	}
	pump();
	for (const auto& one : watched) {
		BOOST_TEST(one.expired());
	}
}

// A load that fails because a dependency did holds nothing: its '__parent' links must not make a later reference
// look like a cycle (#958 review).
BOOST_AUTO_TEST_CASE(TheParentLinksOfALoadThatFailedForADependency_DoNotCount)
{
	put("u_w.link", "");
	put("u_u.link", "parent memory://t/u_missing.link\nparent memory://t/u_w.link");
	const std::size_t before = rs->reference_edge_count();
	auto root = load(put("u_a.link", "field memory://t/u_u.link"));
	BOOST_REQUIRE(root.is_ready());
	BOOST_REQUIRE(root.get()->fields.size() == 1u);
	BOOST_TEST(root.get()->fields[0].has_error());
	BOOST_TEST(rs->reference_edge_count() == before + 1);
}

// The cache keys by node and type: the file read as another type is a second block of its node, and its load does
// not take the references of the first one away (#958 review).
BOOST_AUTO_TEST_CASE(TheSameFileReadAsAnotherType_KeepsTheReferencesOfTheFirstBlock)
{
	const auto a = put("n4_a.link", "field memory://t/n4_b.link");
	put("n4_b.link", "field memory://t/n4_a.link");
	const std::size_t before = rs->reference_edge_count();
	auto first = load(a);
	auto second = load(tag_of("n4_b.link"));
	BOOST_REQUIRE(first.is_ready());
	BOOST_TEST(refusals(second) == 1u);
	BOOST_TEST(rs->reference_edge_count() == before + 1);

	auto shadow = require_loaded<shadow_resource>(a);
	BOOST_REQUIRE(shadow.is_ready());
	BOOST_TEST(rs->reference_edge_count() == before + 1);
}

// The graph keeps the references of what is loaded and drops those of what is gone once it has doubled; reaching
// the sweep with everything still held drops nothing.
BOOST_AUTO_TEST_CASE(TheGraph_KeepsTheReferencesOfLiveLoadsPastASweep_AndDoesNotGrowWithReleasedOnes)
{
	put("tip.link", "");
	const std::size_t before = rs->reference_edge_count();
	{
		std::vector<res::res_handle<linked_resource>> held;
		for (int i = 0; i < 300; ++i) {
			held.push_back(load(put("held_" + std::to_string(i) + ".link", "field memory://t/tip.link")));
		}
		BOOST_TEST(rs->reference_edge_count() == before + 300);
	}
	pump();
	for (int i = 0; i < 1000; ++i) {
		load(put("gone_" + std::to_string(i) + ".link", "field memory://t/tip.link"));
		pump();
	}
	BOOST_TEST(rs->reference_edge_count() < 256u);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

// resource_system on a threaded task_system: the two loads of a cycle run on pool threads at the same time.
struct threaded_linked_env
{
	threaded_linked_env()
	{
		std::filesystem::create_directories("./res");
		std::filesystem::create_directories("./sandbox");
		rs = std::make_unique<res::resource_system>(tasks);
		rs->unregistrate_resolver(res::tag::memory);
		ram = &rs->registrate_resolver<test_util::ram_resolver>(res::tag::memory);
		rs->registrate_adapter<linked_adapter>(linked_adapter::INFO);
		linked_adapter::system = rs.get();
	}

	~threaded_linked_env()
	{
		rs.reset();
		linked_adapter::system = nullptr;
	}

	// ram_resolver is not thread safe for writes: everything is stored before any load starts.
	res::tag put(const std::string& name, const std::string& content)
	{
		const res::tag tag{ "memory://c/" + name };
		rs->store(tag, test_util::to_bytes(content));
		return tag;
	}

	ds::task_system tasks; // threaded; outlives rs
	std::unique_ptr<res::resource_system> rs;
	test_util::ram_resolver* ram = nullptr;
};

}

BOOST_AUTO_TEST_SUITE(ResReferenceCycleThreadedTests)

BOOST_AUTO_TEST_CASE(TwoFilesThatReferToEachOther_LoadingOnTwoThreads_RefuseExactlyOneReference)
{
	threaded_linked_env env;
	constexpr int rounds = 64;
	std::vector<std::pair<res::tag, res::tag>> pairs;
	for (int i = 0; i < rounds; ++i) {
		const std::string a = "a_" + std::to_string(i) + ".link";
		const std::string b = "b_" + std::to_string(i) + ".link";
		pairs.emplace_back(env.put(a, "field memory://c/" + b), env.put(b, "field memory://c/" + a));
	}

	for (const auto& [a, b] : pairs) {
		std::weak_ptr<linked_resource> watched_a;
		std::weak_ptr<linked_resource> watched_b;
		{
			auto first = env.rs->require<linked_resource>(a);
			auto second = env.rs->require<linked_resource>(b);
			const auto loaded_a = env.rs->require_sync<linked_resource>(a).get_sync();
			const auto loaded_b = env.rs->require_sync<linked_resource>(b).get_sync();
			BOOST_REQUIRE(loaded_a);
			BOOST_REQUIRE(loaded_b);
			BOOST_TEST(loaded_a->refused.size() + loaded_b->refused.size() == 1u);
			watched_a = loaded_a;
			watched_b = loaded_b;
		}
		// A pool thread may still drop its copy of a block it just settled.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while ((!watched_a.expired() || !watched_b.expired()) && std::chrono::steady_clock::now() < deadline) {
			env.tasks.drain_main();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		BOOST_TEST(watched_a.expired());
		BOOST_TEST(watched_b.expired());
	}
}

BOOST_AUTO_TEST_SUITE_END()
