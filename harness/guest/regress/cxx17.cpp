/*
 * The native C++ compiler and libc++ support C++17: structured bindings,
 * if with an initializer, class template argument deduction,
 * std::optional, std::string_view, std::variant and inline variables.
 */
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

inline constexpr int answer = 42;

static std::optional<int>
parse(std::string_view s)
{
	int v = 0;

	if (s.empty())
		return std::nullopt;
	for (char c : s) {
		if (c < '0' || c > '9')
			return std::nullopt;
		v = v * 10 + (c - '0');
	}
	return v;
}

int
main()
{
	int fail = 0;
	std::map<std::string, int> m{{"a", 1}, {"b", 2}};
	std::variant<int, std::string> var = std::string("x");

	if (auto [a, b] = std::pair{1, 2}; a + b != 3)
		fail = 1;
	for (const auto &[k, v] : m)
		if (k.size() != 1 || v < 1)
			fail = 1;
	if (parse("42").value_or(-1) != answer || parse("4x").has_value())
		fail = 1;
	if (!std::holds_alternative<std::string>(var))
		fail = 1;
	std::printf(fail ? "FAIL\n" : "PASS\n");
	return fail;
}
