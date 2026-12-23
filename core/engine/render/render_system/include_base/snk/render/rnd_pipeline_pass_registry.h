#pragma once
#include <snk/common/snk_api.h>
#include <snk/desc/desc_schema.h>
#include <snk/render/rnd_pipeline_pass.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The pass types a pipeline's `primitive` can name (EPIC-85 section 4, #1620): the engine's primitives now, a module's
// code passes in step 6. Base-only until then: its handle would be a type a module holds by value.
namespace rnd
{
	class pipeline_pass_registry;

	// Takes its type out of the registry when it goes.
	class SNK_API pass_type_registration
	{
	public:
		pass_type_registration() = default;
		pass_type_registration(pipeline_pass_registry& registry, std::string name);
		pass_type_registration(pass_type_registration&& other) noexcept;
		pass_type_registration& operator=(pass_type_registration&& other) noexcept;
		pass_type_registration(const pass_type_registration&) = delete;
		pass_type_registration& operator=(const pass_type_registration&) = delete;
		~pass_type_registration();

		void reset();

	private:
		pipeline_pass_registry* m_registry = nullptr;
		std::string m_name;
	};

	class SNK_API pipeline_pass_registry
	{
	public:
		pipeline_pass_registry();
		~pipeline_pass_registry();
		pipeline_pass_registry(const pipeline_pass_registry&) = delete;
		pipeline_pass_registry& operator=(const pipeline_pass_registry&) = delete;

		// A type of a game module. Empty (and nothing registered, the log says why) when its name has no dot (is_module_pass_type), a
		// type of that name is there already or its params_schema() is no schema.
		[[nodiscard]] pass_type_registration add(std::shared_ptr<pipeline_pass_type> type);
		// A type of the engine: its name has no dot. Else as add().
		[[nodiscard]] pass_type_registration add_engine_type(std::shared_ptr<pipeline_pass_type> type);
		const pipeline_pass_type* find(std::string_view name) const;
		// The registry's own copy of the type's params_schema(); null for a type without one.
		const desc::type_schema* params_of(std::string_view name) const;
		// The names a pipeline may use as `primitive`, in registration order.
		std::vector<std::string> names() const;
		// Moves when a type comes or goes.
		std::uint64_t generation() const noexcept { return m_generation; }

	private:
		struct registered
		{
			// The type's own is not asked again: it is the module's code.
			std::string name;
			std::shared_ptr<pipeline_pass_type> type;
			std::optional<desc::type_schema> params;
		};

		friend class pass_type_registration;
		pass_type_registration insert(std::shared_ptr<pipeline_pass_type> type, bool of_module);
		const registered* find_registered(std::string_view name) const;
		void remove(std::string_view name);

		std::vector<registered> m_types;
		std::uint64_t m_generation = 0;
	};
}
