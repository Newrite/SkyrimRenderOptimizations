#include <SKSE/SKSE.h>
#include <Windows.h>

#include <cstdio>
#include <string_view>

namespace
{
	using Query = bool (*)(const SKSE::QueryInterface*, SKSE::PluginInfo*);
	using Load = bool (*)(const SKSE::LoadInterface*);

	bool CheckPlugin(HMODULE module)
	{
		auto query = reinterpret_cast<Query>(GetProcAddress(module, "SKSEPlugin_Query"));
		auto load = reinterpret_cast<Load>(GetProcAddress(module, "SKSEPlugin_Load"));
		auto* data = reinterpret_cast<const SKSE::PluginVersionData*>(GetProcAddress(module, "SKSEPlugin_Version"));
		if (!query || !load || !data || GetModuleHandleW(L"skyengine.dll")) {
			std::fputs("Missing SKSE export or unexpected SkyEngine dependency\n", stderr);
			return false;
		}

		constexpr REL::Version supported{ 1, 5, 97, 0 };
		constexpr std::string_view expected = "SkyrimRenderOptimizations";
		SKSE::Impl::SKSEInterface host{};
		host.runtimeVersion = supported.pack();
		auto* skse = reinterpret_cast<const SKSE::LoadInterface*>(&host);
		SKSE::PluginInfo info{};
		if (!query(skse, &info) || info.infoVersion != SKSE::PluginInfo::kVersion ||
			!info.name || info.name != expected || data->GetPluginName() != expected ||
			info.version != REL::Version{ 1, 0, 2, 0 }.pack() || info.version != data->GetPluginVersion().pack() ||
			data->compatibleVersions[0] != host.runtimeVersion || data->compatibleVersions[1] != 0) {
			std::fputs("Incorrect 1.5.97 query or metadata\n", stderr);
			return false;
		}

		host.isEditor = 1;
		if (query(skse, &info) || load(skse)) {
			std::fputs("Accepted an editor host\n", stderr);
			return false;
		}
		host.isEditor = 0;
		host.runtimeVersion = REL::Version{ 1, 6, 1170, 0 }.pack();
		if (query(skse, &info) || load(skse) || query(nullptr, &info) || query(skse, nullptr) || load(nullptr)) {
			std::fputs("Accepted an unsupported runtime or invalid SKSE interface\n", stderr);
			return false;
		}
		return true;
	}
}

int wmain(int argc, wchar_t** argv)
{
	if (argc != 2) {
		return 2;
	}
	const auto module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!module) {
		std::fprintf(stderr, "Cannot load standalone DLL, Windows error %lu\n", GetLastError());
		return 1;
	}
	const auto release = SKSE::stl::scope_exit([module] { FreeLibrary(module); });
	return CheckPlugin(module) ? 0 : 1;
}
