#pragma once
#include <snk/common/snk_api.h>
#include <snk/render/rnd_pipeline_pass.h>

#include <memory>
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

		// Empty (and nothing registered) when a type of that name is there already.
		[[nodiscard]] pass_type_registration add(std::shared_ptr<pipeline_pass_type> type);
		const pipeline_pass_type* find(std::string_view name) const;
		// The names a pipeline may use as `primitive`, in registration order. The views stay valid while their types
		// are registered.
		std::vector<std::string_view> names() const;

	private:
		friend class pass_type_registration;
		void remove(std::string_view name);

		std::vector<std::shared_ptr<pipeline_pass_type>> m_types;
	};
}
