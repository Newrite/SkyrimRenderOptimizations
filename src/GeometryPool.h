#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <span>

namespace SkinPalettes
{
	// Borrowed for one allocation on the immediate render thread. Each native
	// slot owns one COM reference to its buffer and one to its completion query.
	struct GeometryRing
	{
		static constexpr UINT capacity = 4 * 1024 * 1024;
		static constexpr UINT slots = 3;

		std::span<ID3D11Buffer*, slots> buffers;
		std::span<ID3D11Query*, slots> queries;
		std::span<std::uint8_t, slots> ready;
		UINT current;
		UINT used;

		bool Wraps(UINT bytes) const
		{
			return bytes <= capacity && used <= capacity && bytes > capacity - used;
		}
	};

#ifdef SRO_DIAGNOSTICS
	class GeometryPool
	{
	public:
		enum class Rotation { Native, Exchanged, Exhausted, Incompatible, QueryFailed };

		GeometryPool() = default;
		GeometryPool(const GeometryPool&) = delete;
		GeometryPool& operator=(const GeometryPool&) = delete;

		// Pass nullptr to release the extras. A failure stays latched until
		// the next activation or a change of immediate context.
		HRESULT BeginDraw(ID3D11DeviceContext* context);
		HRESULT Status() const { return status_; }
		Rotation BeforeAllocate(GeometryRing ring, UINT bytes);

	private:
		struct Spare
		{
			Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
			Microsoft::WRL::ComPtr<ID3D11Query> query;
			bool pending{};
		};

		HRESULT CreateSpares();
		bool Compatible(GeometryRing ring) const;

		Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
		Microsoft::WRL::ComPtr<ID3D11Device> device_;
		std::array<Spare, 5> spares_{};
		std::size_t cursor_{};
		HRESULT status_{ S_FALSE };
	};
#endif
}
