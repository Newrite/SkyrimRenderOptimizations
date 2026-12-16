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
		const UINT& current;
		const UINT& used;
		ID3D11DeviceContext* const& context;
		const std::uint64_t& generation;
	};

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
#ifdef SRO_DIAGNOSTICS
		unsigned Pages() const { return static_cast<unsigned>(count_); }
#endif

		// Called after the engine retires the current slot but before it
		// checks the next one. A pending query is never evidence of readiness.
		using PollEvent = HRESULT(ID3D11DeviceContext&, ID3D11Query&, BOOL&);
		Rotation AfterEnd(GeometryRing ring, ID3D11Asynchronous* ended, PollEvent& poll = Probe);

	private:
		struct Spare
		{
			Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
			Microsoft::WRL::ComPtr<ID3D11Query> query;
			bool pending{};
		};

		static HRESULT Probe(ID3D11DeviceContext& context, ID3D11Query& query, BOOL& done);
		HRESULT AddSpare();
		bool AcceptSlots(GeometryRing ring);
		bool SameSlots(GeometryRing ring) const;

		// Identity only. These references remain owned by the native ring.
		struct Identity
		{
			ID3D11Buffer* buffer{};
			ID3D11Query* query{};
		};
		std::array<Identity, GeometryRing::slots> slots_{};

		Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
		Microsoft::WRL::ComPtr<ID3D11Device> device_;
		// At most 20 MiB in addition to the three native pages.
		std::array<Spare, 5> spares_{};
		std::size_t count_{};
		bool grow_{};
		std::size_t cursor_{};
		HRESULT status_{ S_FALSE };
	};
}
