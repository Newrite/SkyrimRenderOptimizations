#include "PaletteHook.h"

#include <SKSE/SKSE.h>
#include <Windows.h>

namespace
{
	constexpr auto name = "SkyrimRenderOptimizations";
	constexpr REL::Version version{ SRO_VERSION };
	constexpr REL::Version runtime{ 1, 5, 97, 0 };

	bool Supported(const SKSE::QueryInterface* skse)
	{
		return skse && !skse->IsEditor() && skse->RuntimeVersion() == runtime;
	}

	void OnMessage(SKSE::MessagingInterface::Message* message)
	{
		if (message && message->type == SKSE::MessagingInterface::kDataLoaded) {
			if (GetModuleHandleW(L"NpcRenderProbe.dll")) {
				SKSE::log::warn("NpcRenderProbe loaded, skipping shared render hook sites");
				return;
			}
			SkinPalettes::Install();
		}
	}
}

extern "C" __declspec(dllexport) constinit SKSE::PluginVersionData SKSEPlugin_Version = [] {
	SKSE::PluginVersionData data;
	data.PluginName(name);
	data.PluginVersion(version);
	data.CompatibleVersions({ runtime });
	return data;
}();

extern "C" __declspec(dllexport) bool SKSEPlugin_Query(const SKSE::QueryInterface* skse, SKSE::PluginInfo* info)
{
	if (!info) {
		return false;
	}
	info->infoVersion = SKSE::PluginInfo::kVersion;
	info->name = name;
	info->version = version.pack();
	return Supported(skse);
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const SKSE::LoadInterface* skse)
{
	if (!Supported(skse)) {
		return false;
	}

	SKSE::Init(skse, { .logName = name, .trampoline = true, .trampolineSize = SkinPalettes::trampolineBytes });
	const auto* messaging = SKSE::GetMessagingInterface();
	return messaging && messaging->RegisterListener(OnMessage);
}
