#include <SKSE/SKSE.h>

#include "RenderMode.h"

#include <filesystem>
#include <format>
#include <string_view>
#include <system_error>

namespace
{
	using namespace SkinPalettes;

	std::string Name(std::string_view mode)
	{
		return std::format("Local\\SkyEngine-Palette-{}-{}", GetCurrentProcessId(), mode);
	}

	bool Unavailable(std::string_view mode)
	{
		const auto handle = OpenEventA(EVENT_MODIFY_STATE, FALSE, Name(mode).c_str());
		if (handle) {
			CloseHandle(handle);
			return false;
		}
		return GetLastError() == ERROR_FILE_NOT_FOUND;
	}

	bool Select(RenderMode& control, std::string_view name, Mode expected)
	{
		const auto event = OpenEventA(EVENT_MODIFY_STATE, FALSE, Name(name).c_str());
		if (!event) {
			return false;
		}
		const auto close = SKSE::stl::scope_exit([event] { CloseHandle(event); });
		return SetEvent(event) && control.Begin() == expected && control.Begin() == expected;
	}

	bool ExerciseControls(const std::filesystem::path& out)
	{
		constexpr RenderPlan shared{
			.palettes = true,
			.allocator = true,
			.materials = { true, true },
			.passLoop = true
		};
		RenderMode control;

		// A collision after creating the first events must roll everything back.
		const auto conflict = CreateEventA(nullptr, FALSE, FALSE, Name("utility").c_str());
		if (!conflict) {
			return false;
		}
		const bool refused = !control.Start(Mode::Constants, shared, out);
		CloseHandle(conflict);
		if (!refused || !Unavailable("off") || !Unavailable("draw") || !Unavailable("utility")) {
			return false;
		}

		// Creating all events but failing to open the CSV must be atomic, too.
		if (control.Start(Mode::Constants, shared, out / "missing") ||
			!Unavailable("off") || !Unavailable("constants")) {
			return false;
		}

		return control.Start(Mode::Constants, shared, out) && control.Begin() == Mode::Constants &&
			Unavailable("mesh") && Unavailable("simd") && Unavailable("lookup") &&
			Select(control, "off", Mode::Native) && Select(control, "pool", Mode::Pool) &&
			Select(control, "utility", Mode::Utility) &&
			Select(control, "draw", Mode::Draw) && Select(control, "constants", Mode::Constants);
	}
}

int main()
{
	namespace fs = std::filesystem;
	std::error_code ec;
	const auto out = fs::temp_directory_path(ec) / std::format("SRO-controls-{}", GetCurrentProcessId());
	if (ec || !fs::create_directory(out, ec)) {
		return 2;
	}

	const bool ok = ExerciseControls(out) && Unavailable("constants");
	fs::remove_all(out, ec);
	return ok && !ec ? 0 : 1;
}
