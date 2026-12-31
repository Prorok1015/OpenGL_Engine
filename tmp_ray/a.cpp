#include <string_view>
#include <cstdlib>
namespace engine::detail{ [[noreturn]] void assert_failed(std::string_view,const char*,int){ std::abort(); } }
