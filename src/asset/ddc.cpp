#include "toaster_editor/asset/ddc.hpp"

#include <fstream>
#include <print>
#include <thread>

#include "toaster_editor/asset/editor_asset_manager.hpp"

namespace tste
{
	constexpr uint64 c_fnv1aOffsetBasis{14695981039346656037ull};
	constexpr uint64 c_fnv1aPrime{1099511628211ull};

	auto _fnv1a_append_bytes(uint64 &p_out_hash, const void *p_data, uint64 p_size) -> void
	{
		const auto bytes{static_cast<const uint8 *>(p_data)};
		for (uint64 i{0ull}; i < p_size; ++i)
		{
			p_out_hash ^= static_cast<uint64>(bytes[i]);
			p_out_hash *= c_fnv1aPrime;
		}
	}

	template<typename Type>
	auto _fnv1a_append(uint64 &p_out_hash, const Type &p_value) -> void
	{
		_fnv1a_append_bytes(p_out_hash, &p_value, sizeof(Type));
	}

	auto ddc_hash_metadata(const AssetMetadata &p_metadata) -> uint64
	{
		uint64 out_hash{c_fnv1aOffsetBasis};

		_fnv1a_append(out_hash, c_ddcVersion);
		_fnv1a_append(out_hash, p_metadata.id);
		_fnv1a_append(out_hash, p_metadata.type);
		_fnv1a_append(out_hash, p_metadata.sourceWriteTime);
		_fnv1a_append(out_hash, p_metadata.metaWriteTime);

		std::visit([&out_hash]<typename Type>(const Type &p_import_settings) -> void
		{
			using Settings = std::decay_t<Type>;

			if constexpr (std::is_same_v<Settings, TextureImportSettings>)
			{
				_fnv1a_append(out_hash, p_import_settings.srgb);
				_fnv1a_append(out_hash, p_import_settings.generateMips);
			}
			else if constexpr (std::is_same_v<Settings, StaticMeshImportSettings>)
			{
			}
		}, p_metadata.importSettings);

		std::println("Metadata hash: {}", out_hash);

		return out_hash;
	}

	auto ddc_resolve_path(const std::filesystem::path &p_cache_dir, uint64 p_hash) -> std::filesystem::path
	{
		const String hex_hash{std::format("{:016x}", p_hash)};
		return p_cache_dir / ".ddc" / hex_hash.substr(0ull, 2ull) / std::format("{}.tcache", hex_hash);
	}

	auto ddc_write_atomic(const std::filesystem::path &p_dst_path, std::span<const std::span<const uint8>> p_data) -> bool
	{
		std::error_code error_code{};
		std::filesystem::create_directories(p_dst_path.parent_path(), error_code);
		if (error_code)
			return false;

		const uint64          temp_path_hash{std::hash<std::thread::id>{}(std::this_thread::get_id())};
		std::filesystem::path temp_path{p_dst_path};
		temp_path.concat(std::format(".{:016x}.ttmp", temp_path_hash));

		{
			std::ofstream out_file{temp_path, std::ios::out | std::ios::trunc | std::ios::binary};
			if (!out_file.is_open())
				return false;

			for (const auto &chunk: p_data)
			{
				if (!chunk.empty())
					out_file.write(reinterpret_cast<CString>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
			}

			if (!out_file.good())
			{
				out_file.close();
				std::filesystem::remove(temp_path, error_code);
				return false;
			}
		}

		std::filesystem::rename(temp_path, p_dst_path, error_code);
		if (error_code)
		{
			std::filesystem::remove(temp_path, error_code);
			return false;
		}

		return true;
	}

	auto ddc_invalidate_all(const std::filesystem::path &p_cache_dir) -> bool
	{
		std::error_code error_code{};
		std::filesystem::remove_all(p_cache_dir / ".ddc", error_code);
		if (error_code)
			return false;

		return true;
	}

	auto texture_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedTexturePayload &p_payload) -> bool
	{
		const ToastedAssetBaseHeader base_header{
			.magic = TST_ENUM_VAL(EToastedAssetMagic::eTexture),
			.version = c_ddcVersion,
			.assetId = p_id,
			.payloadSize = sizeof(ToastedTextureHeader) + p_payload.pixelData.size()
		};

		const ToastedTextureHeader texture_header{
			.extent = p_payload.extent,
			.mipLevels = p_payload.mipLevels,
			.format = p_payload.format,
			.pixelDataSize = p_payload.pixelData.size()
		};

		const Array<std::span<const uint8>, 3u> file_data{
			std::span{reinterpret_cast<const uint8 *>(&base_header), sizeof(ToastedAssetBaseHeader)},
			std::span{reinterpret_cast<const uint8 *>(&texture_header), sizeof(ToastedTextureHeader)},
			std::span{p_payload.pixelData.data(), p_payload.pixelData.size()}
		};

		return ddc_write_atomic(p_dst_path, file_data);
	}

	auto texture_binary_deserialise(const std::filesystem::path &p_src_path, DecodedTexturePayload &p_out_payload) -> bool
	{
		std::ifstream in_file{p_src_path, std::ios::in | std::ios::binary};
		if (!in_file.is_open())
			return false;

		ToastedAssetBaseHeader base_header{};
		in_file.read(reinterpret_cast<char *>(&base_header), sizeof(ToastedAssetBaseHeader));
		if (!in_file.good() || base_header.magic != TST_ENUM_VAL(EToastedAssetMagic::eTexture) || base_header.version != c_ddcVersion || base_header.payloadSize < sizeof(
				ToastedTextureHeader))
		{
			return false;
		}

		ToastedTextureHeader texture_header{};
		in_file.read(reinterpret_cast<char *>(&texture_header), sizeof(ToastedTextureHeader));
		if (!in_file.good() || base_header.payloadSize != (sizeof(ToastedTextureHeader) + texture_header.pixelDataSize))
			return false;

		p_out_payload.extent    = texture_header.extent;
		p_out_payload.mipLevels = texture_header.mipLevels;
		p_out_payload.format    = texture_header.format;
		p_out_payload.pixelData.resize(texture_header.pixelDataSize);

		if (texture_header.pixelDataSize > 0ull)
		{
			in_file.read(reinterpret_cast<char *>(p_out_payload.pixelData.data()), static_cast<std::streamsize>(texture_header.pixelDataSize));
			if (!in_file.good())
				return false;
		}

		return true;
	}
}
