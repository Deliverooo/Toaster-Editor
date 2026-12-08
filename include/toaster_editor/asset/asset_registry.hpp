#pragma once

#include <toast_lib/map.hpp>
#include <toast_lib/string.hpp>

#include "asset_metadata.hpp"

namespace tste
{
	using AssetPathKey = String;

	constexpr auto asset_type_from_extension(StringView p_extension) -> EAssetType
	{
		if (p_extension == ".png" || p_extension == ".jpg")
			return EAssetType::eTexture;
		if (p_extension == ".tmat")
			return EAssetType::eMaterial;
		if (p_extension == ".gltf" || p_extension == ".glb")
			return EAssetType::ePrefab;
		if (p_extension == ".hdr" || p_extension == ".exr")
			return EAssetType::eEnvironment;

		return EAssetType::eMax;
	}

	inline auto asset_path_key_make(const std::filesystem::path &p_root, const std::filesystem::path &p_abs) -> AssetPathKey
	{
		const std::filesystem::path abs{p_abs.is_relative() ? (p_root / p_abs) : p_abs};

		String path_str{abs.lexically_proximate(p_root).generic_string<char, std::char_traits<char>, STLAllocator<char> >()};

		std::ranges::transform(path_str, path_str.begin(), +[](uint8 p_c) noexcept -> int32 { return std::tolower(p_c); });

		return path_str;
	}

	struct AssetRegistry
	{
		std::filesystem::path rootDirectory;

		UnorderedMap<AssetID, AssetMetadata> idToMeta;
		UnorderedMap<AssetPathKey, AssetID>  pathKeyToId;
	};

	auto asset_registry_create(AssetRegistry &p_out_registry, const std::filesystem::path &p_root_dir) -> void;
	auto asset_registry_destroy(AssetRegistry &p_registry) -> void;

	auto asset_registry_register(AssetRegistry &p_registry, const std::filesystem::path &p_path, EAssetType p_type) -> AssetID;
	auto asset_registry_remove(AssetRegistry &p_registry, AssetID p_id) -> void;

	auto asset_registry_get_from_path(const AssetRegistry &p_registry, const std::filesystem::path &p_path) -> AssetID;
	auto asset_registry_try_get(AssetRegistry &p_registry, AssetID p_id) -> AssetMetadata *;
	auto asset_registry_try_get(const AssetRegistry &p_registry, AssetID p_id) -> const AssetMetadata *;
	auto asset_registry_contains(const AssetRegistry &p_registry, AssetID p_id) -> bool;

	// Returns the absolute path to the asset
	auto asset_registry_resolve(const AssetRegistry &p_registry, AssetID p_id) -> std::filesystem::path;

	auto asset_registry_scan(AssetRegistry &p_registry) -> void;
}
