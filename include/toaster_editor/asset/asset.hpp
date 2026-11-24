#pragma once

#include <random>
#include <toast_render/material.hpp>
#include <toast_lib/string.hpp>

#include "../tste_common.hpp"

using namespace toaster;

namespace tste
{
	using AssetID = uint64;

	constexpr AssetID c_invalidAssetId{0ull};

	inline auto asset_id_generate() -> AssetID
	{
		thread_local std::random_device random_device{};
		thread_local std::mt19937_64    random_generator{random_device()};

		const AssetID id{random_generator()};
		return (id == c_invalidAssetId) ? 1ull : id;
	}

	enum class EAssetType : uint8
	{
		eTexture    = 0u,
		eMaterial   = 1u,
		eStaticMesh = 2u,
		eMax        = 3u
	};

	constexpr auto asset_type_to_string(EAssetType p_type) -> CString
	{
		switch (p_type)
		{
			case EAssetType::eTexture: return "Texture";
			case EAssetType::eMaterial: return "Material";
			case EAssetType::eStaticMesh: return "StaticMesh";
			case EAssetType::eMax: return "???";
			default: return "???";
		}
	}

	constexpr auto asset_type_from_string(StringView p_str) -> EAssetType
	{
		if (p_str == "Texture")
			return EAssetType::eTexture;
		if (p_str == "Material")
			return EAssetType::eMaterial;
		if (p_str == "StaticMesh")
			return EAssetType::eStaticMesh;

		return EAssetType::eMax;
	}

	enum class EAssetState : uint8
	{
		eUnloaded,
		eLoading,
		eUploadingToGPU,
		eReady,
		eFailed
	};

	struct TextureAsset;
	TST_DECLARE_HANDLE(TextureAsset);

	struct TextureAsset
	{
		AssetID id{c_invalidAssetId};

		uint32      refCount{0u};
		EAssetState state{EAssetState::eUnloaded};

		gpu::TextureHandle      texture{nullptr};
		gpu::StateTrackerHandle stateTracker{nullptr};
		uint32                  shaderReadHeapSlot{UINT32_MAX};
	};

	struct MaterialAsset;
	TST_DECLARE_HANDLE(MaterialAsset);

	// Used in the serialisation and deserialisation of materials, it is not stored anywhere in the assets
	struct MaterialAssetData
	{
		math::Float4                          albedoColour{1.0f, 1.0f, 1.0f, 1.0f};
		float32                               roughness{0.0f};
		float32                               metalness{0.0f};
		bool                                  backfaceCulling{true};
		bool                                  transparent{false};
		rnd::PerMaterialTextureArray<AssetID> textureIds;
	};

	struct MaterialAsset
	{
		AssetID id{c_invalidAssetId};

		uint32      refCount{0u};
		EAssetState state{EAssetState::eUnloaded};

		rnd::MaterialHandle                              material{nullptr};
		rnd::PerMaterialTextureArray<TextureAssetHandle> textureDeps{};
	};
}
