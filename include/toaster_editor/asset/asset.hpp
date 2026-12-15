#pragma once

#include <random>
#include <toast_lib/atomic.hpp>
#include <toast_lib/string.hpp>
#include <toast_render/material.hpp>
#include <toast_render/mesh.hpp>

#include "toaster_editor/material_table.hpp"
#include "toaster_editor/tste_common.hpp"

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
		eTexture     = 0u,
		eMaterial    = 1u,
		eStaticMesh  = 2u,
		ePrefab      = 3u,
		eEnvironment = 4u,
		eMax         = 5u
	};

	constexpr auto asset_type_to_string(EAssetType p_type) -> CString
	{
		switch (p_type)
		{
			case EAssetType::eTexture: return "Texture";
			case EAssetType::eMaterial: return "Material";
			case EAssetType::eStaticMesh: return "StaticMesh";
			case EAssetType::ePrefab: return "Prefab";
			case EAssetType::eEnvironment: return "Environment";
			case EAssetType::eMax: ;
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
		if (p_str == "Prefab")
			return EAssetType::ePrefab;
		if (p_str == "Environment")
			return EAssetType::eEnvironment;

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

	TST_DECLARE_HANDLE(TextureAsset,);

	struct TextureAsset
	{
		static constexpr EAssetType assetType{EAssetType::eTexture};

		AssetID id{c_invalidAssetId};

		TST_ALIGN_ATOMIC(uint32)      refCount{0u};
		TST_ALIGN_ATOMIC(EAssetState) state{EAssetState::eUnloaded};

		gpu::TextureHandle      texture{nullptr};
		gpu::StateTrackerHandle stateTracker{nullptr};
		uint32                  shaderReadHeapSlot{UINT32_MAX};
	};

	TST_DECLARE_HANDLE(MaterialAsset,);

	// Used in the serialisation and deserialisation of materials, it is not stored anywhere in the assets
	struct MaterialAssetData
	{
		rnd::PerMaterialTextureArray<AssetID> textureIds;
		math::Float4                          albedoColour{1.0f, 1.0f, 1.0f, 1.0f};
		float32                               roughness{0.0f};
		float32                               metalness{0.0f};
		rnd::EMaterialFlags                   flags{0u};
	};

	struct MaterialAsset
	{
		static constexpr EAssetType assetType{EAssetType::eMaterial};

		AssetID id{c_invalidAssetId};

		TST_ALIGN_ATOMIC(uint32)      refCount{0u};
		TST_ALIGN_ATOMIC(EAssetState) state{EAssetState::eUnloaded};

		rnd::MaterialHandle                              material{nullptr};
		rnd::PerMaterialTextureArray<TextureAssetHandle> textureDeps{};
	};

	TST_DECLARE_HANDLE(StaticMeshAsset,);

	struct StaticMeshAsset
	{
		static constexpr EAssetType assetType{EAssetType::eStaticMesh};

		AssetID id{c_invalidAssetId};

		TST_ALIGN_ATOMIC(uint32)      refCount{0u};
		TST_ALIGN_ATOMIC(EAssetState) state{EAssetState::eUnloaded};

		rnd::StaticMeshHandle       staticMesh{nullptr};
		gpu::StateTrackerHandle     stateTracker{nullptr};
		Vector<MaterialAssetHandle> materialDeps{};
		MaterialTable               defaultMaterialTable; // This is the base material table used if no overrides are present in StaticMeshComponent
	};

	enum class EPrefabNodeFlagBits : uint8 { eNone = 0u, eHasMesh = TST_BIT(0u), eHasPointLight = TST_BIT(1u) };
	TST_SPECIALISE_FLAGS(EPrefabNodeFlagBits, EPrefabNodeFlags);

	struct PrefabNode
	{
		String           name;
		uint32           parentIndex{UINT32_MAX};
		EPrefabNodeFlags flags{EPrefabNodeFlagBits::eNone};

		math::Float3 translation{0.0f, 0.0f, 0.0f};
		math::Float4 orientation{0.0f, 0.0f, 0.0f, 1.0f};
		math::Float3 scale{1.0f, 1.0f, 1.0f};

		AssetID         meshId{c_invalidAssetId};
		Vector<AssetID> materialOverrides;

		math::Float3 pointLightColour{1.0f, 1.0f, 1.0f};
		float32      pointLightIntensity{1.0f};
	};

	TST_DECLARE_HANDLE(PrefabAsset,);

	struct PrefabAsset
	{
		static constexpr EAssetType assetType{EAssetType::ePrefab};

		AssetID id{c_invalidAssetId};

		TST_ALIGN_ATOMIC(uint32)      refCount{0u};
		TST_ALIGN_ATOMIC(EAssetState) state{EAssetState::eUnloaded};

		Vector<PrefabNode> nodes;
	};

	TST_DECLARE_HANDLE(EnvironmentAsset,);

	enum class EEnvironmentMapType : uint8 { eSkybox = 0u, eDiffuseIrradiance = 1u, eMax = 2u };

	struct EnvironmentAsset
	{
		static constexpr EAssetType assetType{EAssetType::eEnvironment};

		AssetID id{c_invalidAssetId};

		TST_ALIGN_ATOMIC(uint32)      refCount{0u};
		TST_ALIGN_ATOMIC(EAssetState) state{EAssetState::eUnloaded};

		TST_EARRAY(gpu::TextureHandle, EEnvironmentMapType) textures;
		TST_EARRAY(uint32, EEnvironmentMapType)             shaderReadHeapSlots;

		gpu::StateTrackerHandle stateTracker{nullptr};
	};
}
