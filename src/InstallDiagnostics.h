#pragma once

#include <cstddef>
#include <cstdint>

namespace SkinPalettes
{
	// Scope contains only the read-only compatibility checks. No inspection
	// infrastructure or instruction decoding runs inside installed render hooks.
	class InstallDiagnostics
	{
	public:
		explicit InstallDiagnostics(std::uintptr_t base);
		~InstallDiagnostics();
		InstallDiagnostics(const InstallDiagnostics&) = delete;
		InstallDiagnostics& operator=(const InstallDiagnostics&) = delete;

	private:
		const void* reference_{};
	};

	void ReportCodeSite(const char* path, std::uintptr_t address, std::size_t length, bool match);
	void ReportRedirectCheck(const char* path, std::uintptr_t branch, std::uintptr_t target, std::size_t length,
		std::uint64_t expectedHash, std::uint64_t actualHash, bool read, bool operandsMatch);
	void ReportSunSites(std::uintptr_t base);
}
