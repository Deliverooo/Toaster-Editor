#pragma once

#include <filesystem>

#include <toast_lib/map.hpp>
#include <toast_lib/pool.hpp>
#include <toast_lib/queue.hpp>
#include <toast_lib/set.hpp>

#include <toast_render/mesh.hpp>

#include "asset_registry.hpp"
#include "ddc.hpp"

#include <shared_mutex>

#include <taskflow/taskflow.hpp>

namespace tste
{
	struct Samplers;
	struct ShaderLibrary;

	struct CompletedDiskJob
	{
		AssetID    assetId{c_invalidAssetId};
		void *     payload{nullptr};
		EAssetType type{EAssetType::eMax};
		bool       success{false};
	};

	struct PendingDestroy
	{
		uint64     frame{0ull};
		uint64     handle{0ull};
		EAssetType type{EAssetType::eMax};
	};

	struct EditorAssetManagerDesc
	{
		Samplers *                        samplers{nullptr};
		ShaderLibrary *                   shaderLib{nullptr};
		MaterialTableManager *            materialTblMngr{nullptr};
		rnd::MaterialManager *            materialMngr{nullptr};
		rnd::MeshManager *                meshMngr{nullptr};
		gpu::GPUContext *                 gpuCtx{nullptr};
		gpu::AllocationContext *          allocCtx{nullptr};
		gpu::UploadContext *              uploadCtx{nullptr};
		gpu::FrameContext *               frameCtx{nullptr};
		gpu::ResourceDescriptorHeapHandle resourceHeap{nullptr};
		gpu::SamplerDescriptorHeapHandle  samplerHeap{nullptr};
		std::filesystem::path             cacheDirectory;
	};

	constexpr AssetID c_errorTextureId{1ull};
	constexpr AssetID c_defaultEnvironmentId{2ull};
	constexpr AssetID c_defaultMaterialId{3ull};

	struct BuiltinAssets
	{
		TextureAssetHandle     errorTexture;
		EnvironmentAssetHandle defaultEnvironment;
		MaterialAssetHandle    defaultMaterial;
	};

	struct EditorAssetManager
	{
		EditorAssetManagerDesc desc;
		AssetRegistry          registry;

		FixedPool<TextureAsset>     textureAssets;
		FixedPool<MaterialAsset>    materialAssets;
		FixedPool<StaticMeshAsset>  staticMeshAssets;
		FixedPool<PrefabAsset>      prefabAssets;
		FixedPool<EnvironmentAsset> environmentAssets;

		#define TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP(__handle_type, __name) UnorderedMap<AssetID, __handle_type> __name; std::shared_mutex __name##Mtx

		TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP(TextureAssetHandle, loadedTextures);
		TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP(MaterialAssetHandle, loadedMaterials);
		TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP(StaticMeshAssetHandle, loadedStaticMeshes);
		TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP(PrefabAssetHandle, loadedPrefabs);
		TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP(EnvironmentAssetHandle, loadedEnvironments);

		#undef TSTE_REGISTER_ASSET_ID_TO_HANDLE_MAP

		// Probably the only unique_ptr in this entire project...
		std::unique_ptr<tf::Executor> executor;

		Vector<PendingDestroy> pendingDestroys;
		uint64                 frameCounter{0ull};

		Mutex                   jobQueueMtx;
		Deque<CompletedDiskJob> completedJobs;

		Mutex                 toastMtx;
		ConditionVariable     toastCnd;
		UnorderedSet<AssetID> activeToastings;

		BuiltinAssets builtinAssets;
	};

	auto asset_mngr_create(EditorAssetManager &p_out_mngr, const EditorAssetManagerDesc &p_desc, const std::filesystem::path &p_root_dir) -> void;
	auto asset_mngr_destroy(EditorAssetManager &p_mngr) -> void;
	auto asset_mngr_update(EditorAssetManager &p_mngr) -> void;

	#pragma region texture asset

	auto texture_asset_acquire(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void;
	auto texture_asset_release(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void;

	auto texture_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> TextureAssetHandle;
	auto texture_asset_reimport(EditorAssetManager &p_mngr, AssetID p_id) -> bool;

	auto texture_asset_get(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> TextureAsset *;
	auto texture_asset_get(const EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> const TextureAsset *;

	auto texture_asset_create_from_memory(EditorAssetManager &   p_mngr, AssetID p_id, math::UInt2 p_extent, gpu::EFormat p_format,
										  std::span<const uint8> p_pixels) -> TextureAssetHandle;

	#pragma endregion

	#pragma region material asset

	auto material_asset_acquire(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void;
	auto material_asset_release(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void;

	auto material_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle;
	auto material_asset_set_texture(EditorAssetManager &p_mngr, MaterialAssetHandle p_material, TextureAssetHandle p_texture, rnd::EMaterialTextureType p_type) -> void;

	auto material_asset_get(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> MaterialAsset *;
	auto material_asset_get(const EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> const MaterialAsset *;

	auto material_asset_create_new(EditorAssetManager &p_mngr, const std::filesystem::path &p_relative_dir, StringView p_name) -> AssetID;
	auto material_asset_save(EditorAssetManager &p_mngr, MaterialAssetHandle p_material) -> bool;

	auto material_asset_create_from_memory(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle;

	#pragma endregion

	#pragma region static mesh asset

	auto static_mesh_asset_acquire(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void;
	auto static_mesh_asset_release(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void;

	auto static_mesh_asset_get(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> StaticMeshAsset *;
	auto static_mesh_asset_get(const EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> const StaticMeshAsset *;

	auto static_mesh_asset_get_state(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> EAssetState;
	auto static_mesh_asset_get_rnd_mesh(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> rnd::StaticMeshHandle;

	auto static_mesh_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> StaticMeshAssetHandle;

	#pragma endregion

	#pragma region prefab asset

	auto prefab_asset_acquire(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void;
	auto prefab_asset_release(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void;

	auto prefab_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> PrefabAssetHandle;

	auto prefab_asset_get(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> PrefabAsset *;
	auto prefab_asset_get(const EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> const PrefabAsset *;

	auto prefab_asset_get_sub_assets(EditorAssetManager &p_mngr, AssetID p_id) -> const Vector<SubAssetEntry> *;

	#pragma endregion

	#pragma region environment asset

	auto environment_asset_acquire(EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> void;
	auto environment_asset_release(EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> void;

	auto environment_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> EnvironmentAssetHandle;
	auto environment_asset_reimport(EditorAssetManager &p_mngr, AssetID p_id) -> bool;

	auto environment_asset_get(EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> EnvironmentAsset *;
	auto environment_asset_get(const EditorAssetManager &p_mngr, EnvironmentAssetHandle p_handle) -> const EnvironmentAsset *;

	auto environment_asset_create_from_memory(EditorAssetManager &   p_mngr, AssetID p_id, uint32 p_skybox_resolution, uint32 p_diffuse_irradiance_resolution,
											  gpu::EFormat           p_format, std::span<const uint8> p_skybox_pixels,
											  std::span<const uint8> p_diffuse_irradiance_pixels) -> EnvironmentAssetHandle;

	#pragma endregion
}
