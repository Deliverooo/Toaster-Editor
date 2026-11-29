#pragma once

#include <filesystem>
#include <variant>

#include "asset.hpp"

namespace tste
{
	struct TextureImportSettings
	{
		bool srgb{true};
		bool generateMips{true};
	};

	using SubAssetImportSettings = std::variant<TextureImportSettings, std::monostate>;

	struct SubAssetEntry
	{
		String                 name;
		uint32                 index{0u};
		EAssetType             type{EAssetType::eMax};
		AssetID                id{c_invalidAssetId};
		SubAssetImportSettings importSettings{};
	};

	struct PrefabImportSettings
	{
		Vector<SubAssetEntry> subAssets;
	};

	using AssetImportSettings = std::variant<TextureImportSettings, PrefabImportSettings, std::monostate>;

	constexpr auto asset_import_settings_default(EAssetType p_type) -> AssetImportSettings
	{
		switch (p_type)
		{
			case EAssetType::eTexture: return TextureImportSettings{.generateMips = false};
			case EAssetType::ePrefab: return PrefabImportSettings{};
			case EAssetType::eMax: default: return std::monostate{};
		}
	}

	struct AssetMetadata
	{
		AssetID               id{c_invalidAssetId};
		AssetID               parentId{c_invalidAssetId};
		uint32                subAssetIndex{UINT32_MAX};
		std::filesystem::path path;                  // The relative path to the asset, not the .meta file
		uint64                sourceWriteTime{0ull}; // The last write time to the asset file
		uint64                metaWriteTime{0ull};   // The last write time to the .meta file
		EAssetType            type{EAssetType::eMax};
		AssetImportSettings   importSettings{};
	};

	// Returns weather the file was successfully written to
	auto asset_metadata_serialise(const std::filesystem::path &p_dst_path, const AssetMetadata &p_metadata) -> bool;
	auto asset_metadata_deserialise(const std::filesystem::path &p_src_path, AssetMetadata &p_out_metadata) -> bool;
}
