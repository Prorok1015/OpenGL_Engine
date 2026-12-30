#include <boost/test/unit_test.hpp>
#include "test_module_env.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/game/gs_saves.h>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/res_save_service.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <type_traits>
#include <vector>

BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::save_state)
BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::load_state)

// gs::saves (#1489, EPIC-66): what a game module reaches of the save service: tickets, polls, plain results.
namespace {

namespace fs = std::filesystem;

static_assert(std::is_trivially_copyable_v<gs::save_outcome> && std::is_trivially_copyable_v<gs::load_outcome>);
static_assert(std::is_standard_layout_v<gs::save_ticket> && std::is_standard_layout_v<gs::save_outcome> && std::is_standard_layout_v<gs::load_outcome>);
static_assert(sizeof(gs::save_outcome) == 176 && sizeof(gs::load_outcome) == 176 && sizeof(gs::save_ticket) == 8);

struct saves_fixture : test_util::ram_res_env
{
	saves_fixture()
	{
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
	}

	fs::path saves_dir() const { return dir.path() / "saves"; }

	std::vector<std::string> names_in_saves() const
	{
		std::vector<std::string> names;
		std::error_code ec;
		for (const auto& entry : fs::directory_iterator(saves_dir(), ec)) names.push_back(entry.path().filename().string());
		std::sort(names.begin(), names.end());
		return names;
	}

	gs::save_outcome finish_save(gs::save_ticket ticket)
	{
		pump();
		gs::save_outcome out;
		BOOST_REQUIRE(api.poll_save(ticket, out));
		return out;
	}

	gs::load_outcome finish_load(gs::save_ticket ticket)
	{
		pump();
		gs::load_outcome out;
		BOOST_REQUIRE(api.poll_load(ticket, out));
		return out;
	}

	gs::save_outcome save_text(const char* slot, const std::string& text, std::uint32_t version = 1)
	{
		return finish_save(api.save(slot, text.data(), text.size(), version));
	}

	std::string take(gs::save_ticket ticket, std::size_t size)
	{
		std::string text(size, '\0');
		BOOST_TEST(api.take_loaded(ticket, text.data(), text.size()) == size);
		return text;
	}

	test_util::temp_dir dir{ "gs_saves" };
	res::save_service service{ tasks, *rs };
	gs::saves api{ service };
};

// What the module below found in its own storage.
struct module_view
{
	gs::saves* saves = nullptr;
	bool sees_service = false;
};

class saving_module final : public gs::game_module
{
public:
	explicit saving_module(module_view& view) : m_view(view) {}
	std::string_view name() const override { return "saving_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		m_view.saves = &data.require<gs::saves>();
		m_view.sees_service = data.has_value<res::save_service>();
	}

private:
	module_view& m_view;
};

struct module_saves_fixture : test_util::module_env
{
	module_saves_fixture()
	{
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
		root.construct<res::save_service>(tasks, *rs);
		root.construct<gs::saves>(root.require<res::save_service>());
	}

	test_util::temp_dir dir{ "gs_module_saves" };
};

}

BOOST_AUTO_TEST_SUITE(GsSaves)

BOOST_FIXTURE_TEST_CASE(ASavedSlot_IsLoadedByTicketsWithTheGamesVersion_IntoTheModulesBuffer, saves_fixture)
{
	const gs::save_ticket writing = api.save("slot", "hello save", 10, 7);
	BOOST_REQUIRE(writing.valid());
	gs::save_outcome pending;
	BOOST_TEST(!api.poll_save(writing, pending));
	const gs::save_outcome saved = finish_save(writing);
	BOOST_TEST(saved.status == gs::save_state::ok);
	BOOST_TEST(saved.bytes > 10u);
	BOOST_TEST(api.live() == 0u);

	const gs::save_ticket reading = api.load("slot");
	const gs::load_outcome loaded = finish_load(reading);
	BOOST_TEST(loaded.status == gs::load_state::ok);
	BOOST_TEST(loaded.format_version == 7u);
	BOOST_TEST(loaded.size == 10u);
	BOOST_TEST(api.live() == 1u);
	BOOST_TEST(take(reading, 10) == "hello save");
	BOOST_TEST(api.live() == 0u);
}

BOOST_FIXTURE_TEST_CASE(ATooSmallBuffer_TakesNothing_AndKeepsTheTicket, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "twelve bytes").status == gs::save_state::ok);
	const gs::save_ticket reading = api.load("slot");
	BOOST_REQUIRE(finish_load(reading).size == 12u);

	char small[4] = {};
	BOOST_TEST(api.take_loaded(reading, small, sizeof(small)) == 0u);
	BOOST_TEST(api.take_loaded(reading, nullptr, 100) == 0u);
	BOOST_TEST(api.live() == 1u);
	BOOST_TEST(take(reading, 12) == "twelve bytes");
}

BOOST_FIXTURE_TEST_CASE(ATicketIsInvalidOnceItsBytesAreTaken_OrItWasDropped, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "bytes").status == gs::save_state::ok);

	const gs::save_ticket taken = api.load("slot");
	finish_load(taken);
	BOOST_TEST(take(taken, 5) == "bytes");
	char again[16] = {};
	gs::load_outcome out;
	BOOST_TEST(api.take_loaded(taken, again, sizeof(again)) == 0u);
	BOOST_TEST(!api.poll_load(taken, out));

	const gs::save_ticket dropped = api.load("slot");
	finish_load(dropped);
	api.drop(dropped);
	BOOST_TEST(api.take_loaded(dropped, again, sizeof(again)) == 0u);
	BOOST_TEST(!api.poll_load(dropped, out));
	BOOST_TEST(api.live() == 0u);

	api.drop(dropped);
	api.drop(gs::save_ticket{});
	BOOST_TEST(api.live() == 0u);
}

BOOST_FIXTURE_TEST_CASE(AWriteTicketIsConsumedByItsPoll_AndAWrongKindOfPollLeavesItAlone, saves_fixture)
{
	const gs::save_ticket writing = api.save("slot", "x", 1, 1);
	pump();
	gs::load_outcome wrong;
	BOOST_TEST(!api.poll_load(writing, wrong));
	char sink[8] = {};
	BOOST_TEST(api.take_loaded(writing, sink, sizeof(sink)) == 0u);
	BOOST_TEST(api.live() == 1u);
	gs::save_outcome out;
	BOOST_TEST(api.poll_save(writing, out));
	BOOST_TEST(!api.poll_save(writing, out));
	BOOST_TEST(api.live() == 0u);

	const gs::save_ticket reading = api.load("slot");
	pump();
	BOOST_TEST(!api.poll_save(reading, out));
	api.drop(reading);
}

BOOST_FIXTURE_TEST_CASE(ALoadWithoutBytes_IsGoneWithItsAnswer, saves_fixture)
{
	const gs::load_outcome missing = finish_load(api.load("nothing"));
	BOOST_TEST(missing.status == gs::load_state::missing);
	BOOST_TEST(missing.size == 0u);
	BOOST_TEST(api.live() == 0u);
}

BOOST_FIXTURE_TEST_CASE(NullArguments_AndTooManyTickets_GiveTheTicketZero, saves_fixture)
{
	BOOST_TEST(!api.save(nullptr, "x", 1, 1).valid());
	BOOST_TEST(!api.save("slot", nullptr, 1, 1).valid());
	BOOST_TEST(!api.load(nullptr).valid());
	BOOST_TEST(!api.load_backup(nullptr).valid());
	BOOST_TEST(!api.discard(nullptr).valid());

	BOOST_REQUIRE(save_text("kept", "kept bytes").status == gs::save_state::ok);
	std::vector<gs::save_ticket> held;
	for (std::size_t i = 0; i < gs::saves::k_max_tickets; ++i) held.push_back(api.load("nothing"));
	BOOST_TEST(api.live() == gs::saves::k_max_tickets);
	BOOST_TEST(!api.load("nothing").valid());
	BOOST_TEST(!api.load_backup("nothing").valid());
	BOOST_TEST(!api.save("kept", "overwritten", 11, 1).valid());
	BOOST_TEST(!api.discard("kept").valid());
	pump();
	service.flush();
	for (const gs::save_ticket ticket : held) api.drop(ticket);
	BOOST_TEST(api.live() == 0u);
	BOOST_TEST(fs::exists(saves_dir() / "kept.sav"));
	BOOST_TEST(names_in_saves() == (std::vector<std::string>{ "kept.sav" }), boost::test_tools::per_element());
	const gs::load_outcome kept = finish_load(api.load("kept"));
	BOOST_TEST(kept.status == gs::load_state::ok);
	BOOST_TEST(kept.size == 10u);
}

BOOST_FIXTURE_TEST_CASE(DropAll_ForgetsEveryTicket_AndTheirBytes, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "bytes").status == gs::save_state::ok);
	const gs::save_ticket reading = api.load("slot");
	finish_load(reading);
	const gs::save_ticket writing = api.save("other", "x", 1, 1);
	BOOST_TEST(api.live() == 2u);
	api.drop_all();
	BOOST_TEST(api.live() == 0u);
	char sink[8] = {};
	BOOST_TEST(api.take_loaded(reading, sink, sizeof(sink)) == 0u);
	gs::save_outcome out;
	BOOST_TEST(api.poll_save(writing, out));
	BOOST_TEST(!api.poll_save(writing, out));
	pump();
	service.flush();
	BOOST_TEST(api.load("slot").valid());
	pump();
}

BOOST_FIXTURE_TEST_CASE(ADroppedLoad_AnswersOnceWithAnError_WithoutItsBytes, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "bytes").status == gs::save_state::ok);
	const gs::save_ticket reading = api.load("slot");
	pump();
	service.flush();
	api.drop_all();
	gs::save_outcome of_a_write;
	BOOST_TEST(!api.poll_save(reading, of_a_write));
	gs::load_outcome out;
	BOOST_REQUIRE(api.poll_load(reading, out));
	BOOST_TEST(out.status == gs::load_state::io_error);
	BOOST_TEST(out.size == 0u);
	BOOST_TEST(std::string{ out.error }.find("dropped") != std::string::npos);
	char sink[8] = {};
	BOOST_TEST(api.take_loaded(reading, sink, sizeof(sink)) == 0u);
	BOOST_TEST(!api.poll_load(reading, out));
}

BOOST_FIXTURE_TEST_CASE(ADroppedWriteThatHadFinished_AnswersWithItsResult, saves_fixture)
{
	const gs::save_ticket writing = api.save("slot", "bytes", 5, 1);
	const gs::save_ticket refused = api.save("Bad Name!", "bytes", 5, 1);
	pump();
	service.flush();
	api.drop_all();
	gs::save_outcome out;
	BOOST_REQUIRE(api.poll_save(writing, out));
	BOOST_TEST(out.status == gs::save_state::ok);
	BOOST_TEST(out.bytes > 5u);
	BOOST_REQUIRE(api.poll_save(refused, out));
	BOOST_TEST(out.status == gs::save_state::refused);
	BOOST_TEST(!api.poll_save(writing, out));
	BOOST_TEST(fs::exists(saves_dir() / "slot.sav"));
}

// The old ticket must not take the result of a new one.
BOOST_FIXTURE_TEST_CASE(ATicketTakenAfterDropAll_IsNotOneOfTheDropped, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "new bytes").status == gs::save_state::ok);
	const gs::save_ticket old_load = api.load("nothing");
	const gs::save_ticket old_write = api.save("other", "x", 1, 1);
	api.drop_all();
	const gs::save_ticket new_load = api.load("slot");
	const gs::save_ticket new_write = api.save("third", "y", 1, 1);
	for (const gs::save_ticket made : { new_load, new_write }) {
		BOOST_TEST(made.valid());
		BOOST_TEST(made.id != old_load.id);
		BOOST_TEST(made.id != old_write.id);
	}
	pump();
	service.flush();
	gs::load_outcome out;
	BOOST_REQUIRE(api.poll_load(old_load, out));
	BOOST_TEST(out.status == gs::load_state::io_error);
	const gs::load_outcome fresh = finish_load(new_load);
	BOOST_TEST(fresh.status == gs::load_state::ok);
	BOOST_TEST(take(new_load, fresh.size) == "new bytes");
	BOOST_TEST(finish_save(new_write).status == gs::save_state::ok);
}

BOOST_FIXTURE_TEST_CASE(ADroppedTicket_OutlivesTheNextDropAll_AndGoesWithDrop, saves_fixture)
{
	const gs::save_ticket kept = api.load("nothing");
	const gs::save_ticket forgotten = api.load("nothing");
	pump();
	service.flush();
	api.drop_all();
	api.drop_all();
	api.drop(forgotten);
	gs::load_outcome out;
	BOOST_TEST(!api.poll_load(forgotten, out));
	BOOST_REQUIRE(api.poll_load(kept, out));
	BOOST_TEST(out.status == gs::load_state::io_error);
	BOOST_TEST(api.live() == 0u);
}

BOOST_FIXTURE_TEST_CASE(OnlyTheNewestDroppedTicketsAreRemembered, saves_fixture)
{
	const gs::save_ticket first = api.load("nothing");
	gs::save_ticket last;
	for (int session = 0; session < 5; ++session) {
		while (api.live() < gs::saves::k_max_tickets) last = api.load("nothing");
		pump();
		service.flush();
		api.drop_all();
	}
	gs::load_outcome out;
	BOOST_TEST(!api.poll_load(first, out));
	BOOST_TEST(api.poll_load(last, out));
}

BOOST_FIXTURE_TEST_CASE(TheErrorText_IsCutAtACharacterBoundary, saves_fixture)
{
	std::string slot;
	for (int i = 0; i < 40; ++i) slot += "\xD0\xB6";
	const gs::save_outcome refused = finish_save(api.save(slot.c_str(), "x", 1, 1));
	BOOST_TEST(refused.status == gs::save_state::refused);
	const std::string text = refused.error;
	BOOST_TEST(text.size() < gs::k_save_text_bytes);
	std::size_t at = text.size();
	while (at > 0 && (static_cast<unsigned char>(text[at - 1]) & 0xC0) == 0x80) --at;
	if (at > 0 && static_cast<unsigned char>(text[at - 1]) >= 0xC0) {
		const unsigned char lead = static_cast<unsigned char>(text[at - 1]);
		const std::size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
		BOOST_TEST(text.size() - (at - 1) == need);
	}
}

BOOST_FIXTURE_TEST_CASE(ABadSlotName_IsARefusalAsAValue_WithTheReasonCutAndTerminated, saves_fixture)
{
	const gs::save_outcome refused = finish_save(api.save("../escape", "x", 1, 1));
	BOOST_TEST(refused.status == gs::save_state::refused);
	BOOST_TEST(std::strlen(refused.error) > 0u);
	BOOST_TEST(std::strlen(refused.error) < gs::k_save_text_bytes);

	const std::string huge(500, 'a');
	const gs::save_outcome long_name = finish_save(api.save(huge.c_str(), "x", 1, 1));
	BOOST_TEST(long_name.status == gs::save_state::refused);
	BOOST_TEST(long_name.error[gs::k_save_text_bytes - 1] == '\0');

	const gs::load_outcome load_refused = finish_load(api.load("Bad Name!"));
	BOOST_TEST(load_refused.status == gs::load_state::refused);
}

BOOST_FIXTURE_TEST_CASE(ANewerBuildsSlot_IsBlocked_ItsBackupIsLoadedAndDiscardFreesTheSlot, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "first").status == gs::save_state::ok);
	const gs::save_outcome second = save_text("slot", "second");
	BOOST_REQUIRE(second.status == gs::save_state::ok);
	BOOST_TEST(second.backup_made == 1u);

	std::string newer;
	{
		std::ifstream in(saves_dir() / "slot.sav", std::ios::binary);
		newer.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	newer[4] = 2;
	std::ofstream(saves_dir() / "slot.sav", std::ios::binary | std::ios::trunc) << newer;

	const gs::load_outcome blocked = finish_load(api.load("slot"));
	BOOST_TEST(blocked.status == gs::load_state::unsupported_version);
	BOOST_TEST(blocked.backup_readable == 1u);

	const gs::save_ticket backup = api.load_backup("slot");
	const gs::load_outcome from_backup = finish_load(backup);
	BOOST_TEST(from_backup.status == gs::load_state::ok_from_backup);
	BOOST_TEST(from_backup.used_backup == 1u);
	BOOST_TEST(take(backup, from_backup.size) == "first");

	const gs::save_outcome refused = save_text("slot", "from the older build");
	BOOST_TEST(refused.status == gs::save_state::refused);

	const gs::save_outcome discarded = finish_save(api.discard("slot"));
	BOOST_TEST(discarded.status == gs::save_state::ok);
	BOOST_TEST(discarded.bytes == 2u);
	BOOST_TEST(!fs::exists(saves_dir() / "slot.sav"));
	BOOST_TEST(save_text("slot", "fresh").status == gs::save_state::ok);
}

BOOST_FIXTURE_TEST_CASE(ADamagedSlot_ReportsWhatWasSetAside, saves_fixture)
{
	BOOST_REQUIRE(save_text("slot", "only").status == gs::save_state::ok);
	{
		std::ofstream out(saves_dir() / "slot.sav", std::ios::binary | std::ios::trunc);
		out << "not a save at all, just damage that is long enough to be read";
	}
	const gs::load_outcome loaded = finish_load(api.load("slot"));
	BOOST_TEST(loaded.status == gs::load_state::corrupt);
	BOOST_TEST(loaded.set_aside == 1u);
	BOOST_TEST(fs::exists(saves_dir() / "slot.sav.corrupt"));
}

// #1901: the tests above hand gs::saves over; a game has only the storage of its layer to take it from.
BOOST_FIXTURE_TEST_CASE(ALoadedGameModule_TakesTheSavesFromItsOwnStorage_AndNotTheServiceUnderThem, module_saves_fixture)
{
	module_view view;
	loader.load(std::make_unique<saving_module>(view), root);
	BOOST_REQUIRE(view.saves == &root.require<gs::saves>());
	BOOST_TEST(!view.sees_service);

	const gs::save_ticket writing = view.saves->save("slot", "five", 4, 1);
	pump();
	gs::save_outcome saved;
	BOOST_REQUIRE(view.saves->poll_save(writing, saved));
	BOOST_TEST(saved.status == gs::save_state::ok);

	const gs::save_ticket reading = view.saves->load("slot");
	pump();
	gs::load_outcome loaded;
	BOOST_REQUIRE(view.saves->poll_load(reading, loaded));
	BOOST_REQUIRE(loaded.size == 4u);
	std::string text(4, '\0');
	BOOST_TEST(view.saves->take_loaded(reading, text.data(), text.size()) == 4u);
	BOOST_TEST(text == "five");
	loader.unload("saving_game", root);
}

BOOST_AUTO_TEST_SUITE_END()
