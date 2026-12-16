#include "LightingBuffer.h"

namespace
{
	using Microsoft::WRL::ComPtr;
	using namespace SkinPalettes;

	bool Readback(ID3D11DeviceContext& context, ID3D11Buffer* source, ID3D11Buffer* staging,
		const std::byte* expected, UINT bytes)
	{
		context.CopyResource(staging, source);
		D3D11_MAPPED_SUBRESOURCE read{};
		if (FAILED(context.Map(staging, 0, D3D11_MAP_READ, 0, &read))) {
			return false;
		}
		const bool equal = std::memcmp(read.pData, expected, bytes) == 0;
		context.Unmap(staging, 0);
		return equal;
	}

	enum class Stage { Vertex, Pixel };

	template <UINT Bytes, Stage Shader, UINT Slot>
	bool ExerciseStream(ID3D11Device& device, ID3D11DeviceContext& context, LightingUpload upload)
	{
		ComPtr<ID3D11Buffer> native, replacement, staging;
		D3D11_BUFFER_DESC desc{ Bytes, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
		if (FAILED(device.CreateBuffer(&desc, nullptr, &native)) ||
			FAILED(device.CreateBuffer(&desc, nullptr, &replacement))) {
			return false;
		}
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(device.CreateBuffer(&desc, nullptr, &staging))) {
			return false;
		}

		LightingStats stats;
		LightingBuffer<Bytes> stream;
		stream.BeginDraw(&context, upload);
		std::array<std::byte, Bytes> data{};
		data.front() = std::byte{ 17 };
		const auto bind = [&](ID3D11Buffer* buffer) {
			if constexpr (Shader == Stage::Vertex) {
				context.VSSetConstantBuffers(Slot, 1, &buffer);
			} else {
				context.PSSetConstantBuffers(Slot, 1, &buffer);
			}
		};

		const auto send = [&](bool reused) {
			auto* source = native.Get();
			const auto before = stats.reused;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(stream.Map(&context, source, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped, stats))) {
				return false;
			}
			std::memcpy(mapped.pData, data.data(), Bytes);
			stream.Unmap(&context, source, 0, stats);
			auto* selected = stream.Take(&context, source, stats);
			if (!selected || selected == source || stats.reused != before + static_cast<unsigned>(reused) ||
				stream.Take(&context, source, stats) != source) {
				return false;
			}
			D3D11_BUFFER_DESC actual{};
			selected->GetDesc(&actual);
			const auto usage = upload == LightingUpload::Update ? D3D11_USAGE_DEFAULT : D3D11_USAGE_DYNAMIC;
			if (actual.Usage != usage || actual.ByteWidth != Bytes) {
				return false;
			}
			bind(selected);
			ComPtr<ID3D11Buffer> bound;
			if constexpr (Shader == Stage::Vertex) {
				context.VSGetConstantBuffers(Slot, 1, &bound);
			} else {
				context.PSGetConstantBuffers(Slot, 1, &bound);
			}
			return bound.Get() == selected && Readback(context, bound.Get(), staging.Get(), data.data(), Bytes);
		};

		if (!send(false)) {
			return false;
		}

		// An unrelated draw may reuse the same native resource and slot.
		D3D11_MAPPED_SUBRESOURCE other{};
		if (FAILED(context.Map(native.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &other))) {
			return false;
		}
		std::memset(other.pData, 0x7E, Bytes);
		context.Unmap(native.Get(), 0);
		bind(native.Get());
		if (!send(true)) {
			return false;
		}

		// Changing the source does not invalidate equal bytes in our
		// private buffer. The new descriptor still has to be checked.
		native.Swap(replacement);
		if (!send(true)) {
			return false;
		}

		for (auto& byte : data) {
			byte ^= std::byte{ 1 };
			if (!send(false)) {
				return false;
			}
		}
		if (!send(true)) {
			return false;
		}
		stream.BeginDraw(&context, upload);
		if (!send(false) || stats.writes != Bytes + 5 || stats.binds != stats.writes ||
			stats.reused != 3 || stats.mismatchedLayout || FAILED(stats.uploadError)) {
			return false;
		}

		// Changing usage on the same context requires a fresh buffer.
		upload = upload == LightingUpload::Update ? LightingUpload::Discard : LightingUpload::Update;
		stream.BeginDraw(&context, upload);
		if (!send(false) || !send(true) || FAILED(stats.uploadError)) {
			return false;
		}

		// An incompatible size must take a complete native Map/Unmap path.
		LightingBuffer<Bytes + 16> incompatible;
		incompatible.BeginDraw(&context, upload);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(incompatible.Map(&context, native.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped, stats))) {
			return false;
		}
		std::memcpy(mapped.pData, data.data(), Bytes);
		incompatible.Unmap(&context, native.Get(), 0, stats);
		if (stats.mismatchedLayout != 1 || incompatible.Take(&context, native.Get(), stats) != native.Get() ||
			!Readback(context, native.Get(), staging.Get(), data.data(), Bytes)) {
			return false;
		}

		// If another hook changes the requested resource, a later native
		// update of the old one must never consume the pending private bind.
		const auto write = [&](std::byte value) {
			if (FAILED(stream.Map(&context, native.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped, stats))) {
				return false;
			}
			data.fill(value);
			std::memcpy(mapped.pData, data.data(), Bytes);
			stream.Unmap(&context, native.Get(), 0, stats);
			return true;
		};
		if (!write(std::byte{ 0x55 }) || stream.Take(&context, replacement.Get(), stats) != replacement.Get() ||
			!Readback(context, native.Get(), staging.Get(), data.data(), Bytes) || !write(std::byte{ 0x72 })) {
			return false;
		}
		auto* selected = stream.Take(&context, native.Get(), stats);
		if (selected != native.Get() || !Readback(context, selected, staging.Get(), data.data(), Bytes) ||
			stats.uploadError != E_UNEXPECTED || FAILED(stats.recoveryError)) {
			return false;
		}

		// If the bind never arrives, another map is also a publication boundary.
		stats = {};
		stream.BeginDraw(&context, upload);
		if (!write(std::byte{ 0x15 })) {
			return false;
		}
		const auto firstWrite = data;
		native.Swap(replacement);
		if (!write(std::byte{ 0x61 }) ||
			!Readback(context, replacement.Get(), staging.Get(), firstWrite.data(), Bytes)) {
			return false;
		}
		selected = stream.Take(&context, native.Get(), stats);
		if (selected != native.Get() || !Readback(context, selected, staging.Get(), data.data(), Bytes) ||
			stats.uploadError != E_UNEXPECTED || FAILED(stats.recoveryError)) {
			return false;
		}

		stats = {};
		stream.BeginDraw(&context, upload);
		if (!write(std::byte{ 0x21 })) {
			return false;
		}
		stream.FinishDraw(stats);
		return stats.uploadError == E_UNEXPECTED && SUCCEEDED(stats.recoveryError) &&
			Readback(context, native.Get(), staging.Get(), data.data(), Bytes);
	}
}

bool ExerciseLightingBuffers(ID3D11Device& device, ID3D11DeviceContext& context)
{
	for (const auto upload : { LightingUpload::Discard, LightingUpload::Update }) {
		if (!ExerciseStream<48, Stage::Vertex, 1>(device, context, upload) ||
			!ExerciseStream<240, Stage::Pixel, 1>(device, context, upload) ||
			!ExerciseStream<16, Stage::Vertex, 1>(device, context, upload)) {
			return false;
		}
	}
	return true;
}
