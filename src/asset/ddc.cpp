#include "toaster_editor/asset/ddc.hpp"

#include <fstream>
#include <print>
#include <thread>

#include "ktx.h"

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
		_fnv1a_append(out_hash, p_metadata.parentId);
		_fnv1a_append(out_hash, p_metadata.subAssetIndex);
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
			if constexpr (std::is_same_v<Settings, EnvironmentImportSettings>)
			{
				_fnv1a_append(out_hash, p_import_settings.skyboxResolution);
				_fnv1a_append(out_hash, p_import_settings.diffuseIrradianceResolution);
			}
		}, p_metadata.importSettings);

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
		// TODO: Look into ktxTexture2_WriteToStream()
		uint8 *                ktx_data{nullptr};
		uint64                 ktx_data_size{0ull};
		const ktx_error_code_e error_code{ktxTexture2_WriteToMemory(p_payload.ktxTexture, &ktx_data, &ktx_data_size)};
		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to write ktx texture to ddc binary");
			TST_FREE(ktx_data);
			return false;
		}

		const ToastedAssetBaseHeader base_header{
			.magic = TST_ENUM_VAL(EToastedAssetMagic::eTexture),
			.version = c_ddcVersion,
			.assetId = p_id,
			.payloadSize = sizeof(ToastedTextureHeader) + ktx_data_size
		};

		const ToastedTextureHeader texture_header{.ktxPayloadSize = ktx_data_size};

		const Array<std::span<const uint8>, 3u> file_data{
			std::span{reinterpret_cast<const uint8 *>(&base_header), sizeof(ToastedAssetBaseHeader)},
			std::span{reinterpret_cast<const uint8 *>(&texture_header), sizeof(ToastedTextureHeader)},
			std::span{ktx_data, ktx_data_size}
		};

		const bool out_success{ddc_write_atomic(p_dst_path, file_data)};
		TST_FREE(ktx_data); // Free the temporary ktx binary data because it is now written to the file
		return out_success;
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
		if (!in_file.good() || base_header.payloadSize != (sizeof(ToastedTextureHeader) + texture_header.ktxPayloadSize))
			return false;

		uint8 *ktx_data{static_cast<uint8 *>(TST_MALLOC(texture_header.ktxPayloadSize))};

		if (texture_header.ktxPayloadSize > 0ull)
		{
			in_file.read(reinterpret_cast<char *>(ktx_data), static_cast<std::streamsize>(texture_header.ktxPayloadSize));
			if (!in_file.good())
				return false;
		}

		const ktx_error_code_e error_code{
			ktxTexture2_CreateFromMemory(ktx_data, texture_header.ktxPayloadSize, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &p_out_payload.ktxTexture)
		};

		TST_FREE(ktx_data);

		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to create ktx texture from ddc binary");
			return false;
		}

		return true;
	}

	auto material_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedMaterialPayload &p_payload) -> bool
	{
		const ToastedAssetBaseHeader base_header{
			.magic = TST_ENUM_VAL(EToastedAssetMagic::eMaterial),
			.version = c_ddcVersion,
			.assetId = p_id,
			.payloadSize = sizeof(ToastedMaterialHeader)
		};

		const ToastedMaterialHeader material_header{
			.textureIds = p_payload.assetData.textureIds,
			.albedoColour = p_payload.assetData.albedoColour,
			.roughness = p_payload.assetData.roughness,
			.metalness = p_payload.assetData.metalness,
			.flags = p_payload.assetData.flags
		};

		const Array<std::span<const uint8>, 2u> file_data{
			std::span{reinterpret_cast<const uint8 *>(&base_header), sizeof(ToastedAssetBaseHeader)},
			std::span{reinterpret_cast<const uint8 *>(&material_header), sizeof(ToastedMaterialHeader)},
		};

		return ddc_write_atomic(p_dst_path, file_data);
	}

	auto material_binary_deserialise(const std::filesystem::path &p_src_path, DecodedMaterialPayload &p_out_payload) -> bool
	{
		std::ifstream in_file{p_src_path, std::ios::in | std::ios::binary};
		if (!in_file.is_open())
			return false;

		ToastedAssetBaseHeader base_header{};
		in_file.read(reinterpret_cast<char *>(&base_header), sizeof(ToastedAssetBaseHeader));
		if (!in_file.good() || base_header.magic != TST_ENUM_VAL(EToastedAssetMagic::eMaterial) || base_header.version != c_ddcVersion || base_header.payloadSize < sizeof
			(ToastedMaterialHeader))
		{
			return false;
		}

		ToastedMaterialHeader material_header{};
		in_file.read(reinterpret_cast<char *>(&material_header), sizeof(ToastedMaterialHeader));
		if (!in_file.good() || base_header.payloadSize != sizeof(ToastedMaterialHeader))
			return false;

		p_out_payload.assetData.albedoColour = material_header.albedoColour;
		p_out_payload.assetData.roughness    = material_header.roughness;
		p_out_payload.assetData.metalness    = material_header.metalness;
		p_out_payload.assetData.flags        = material_header.flags;
		p_out_payload.assetData.textureIds   = material_header.textureIds;

		return true;
	}

	auto static_mesh_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedStaticMeshPayload &p_payload) -> bool
	{
		const uint64 vertex_buffer_size{p_payload.vertices.size() * sizeof(rnd::MeshVertex)};
		const uint64 meshlet_buffer_size{p_payload.meshlets.size() * sizeof(rnd::Meshlet)};
		const uint64 meshlet_vertex_buffer_size{p_payload.meshletVertices.size() * sizeof(uint32)};
		const uint64 meshlet_triangle_buffer_size{p_payload.meshletTriangles.size() * sizeof(uint8)};
		const uint64 material_buffer_size{p_payload.materialIds.size() * sizeof(AssetID)};

		const ToastedAssetBaseHeader base_header{
			.magic = TST_ENUM_VAL(EToastedAssetMagic::eStaticMesh),
			.version = c_ddcVersion,
			.assetId = p_id,
			.payloadSize = sizeof(ToastedStaticMeshHeader) + vertex_buffer_size + meshlet_buffer_size + meshlet_vertex_buffer_size + meshlet_triangle_buffer_size +
						   material_buffer_size
		};

		const ToastedStaticMeshHeader static_mesh_header{
			.boundingSphere = p_payload.boundingSphere,
			.vertexCount = static_cast<uint32>(p_payload.vertices.size()),
			.meshletCount = static_cast<uint32>(p_payload.meshlets.size()),
			.meshletVertexCount = static_cast<uint32>(p_payload.meshletVertices.size()),
			.meshletTriangleCount = static_cast<uint32>(p_payload.meshletTriangles.size()),
			.materialCount = static_cast<uint32>(p_payload.materialIds.size())
		};

		const Array<std::span<const uint8>, 7u> file_data{
			std::span{reinterpret_cast<const uint8 *>(&base_header), sizeof(ToastedAssetBaseHeader)},
			std::span{reinterpret_cast<const uint8 *>(&static_mesh_header), sizeof(ToastedStaticMeshHeader)},
			std::span{reinterpret_cast<const uint8 *>(p_payload.vertices.data()), vertex_buffer_size},
			std::span{reinterpret_cast<const uint8 *>(p_payload.meshlets.data()), meshlet_buffer_size},
			std::span{reinterpret_cast<const uint8 *>(p_payload.meshletVertices.data()), meshlet_vertex_buffer_size},
			std::span{reinterpret_cast<const uint8 *>(p_payload.meshletTriangles.data()), meshlet_triangle_buffer_size},
			std::span{reinterpret_cast<const uint8 *>(p_payload.materialIds.data()), material_buffer_size}
		};

		return ddc_write_atomic(p_dst_path, file_data);
	}

	auto static_mesh_binary_deserialise(const std::filesystem::path &p_src_path, DecodedStaticMeshPayload &p_out_payload) -> bool
	{
		std::ifstream in_file{p_src_path, std::ios::in | std::ios::binary};
		if (!in_file.is_open())
			return false;

		ToastedAssetBaseHeader base_header{};
		in_file.read(reinterpret_cast<char *>(&base_header), sizeof(ToastedAssetBaseHeader));
		if (!in_file.good() || base_header.magic != TST_ENUM_VAL(EToastedAssetMagic::eStaticMesh) || base_header.version != c_ddcVersion || base_header.payloadSize <
			sizeof(ToastedStaticMeshHeader))
		{
			return false;
		}

		ToastedStaticMeshHeader static_mesh_header{};
		in_file.read(reinterpret_cast<char *>(&static_mesh_header), sizeof(ToastedStaticMeshHeader));

		const uint64 vertex_buffer_size{static_mesh_header.vertexCount * sizeof(rnd::MeshVertex)};
		const uint64 meshlet_buffer_size{static_mesh_header.meshletCount * sizeof(rnd::Meshlet)};
		const uint64 meshlet_vertex_buffer_size{static_mesh_header.meshletVertexCount * sizeof(uint32)};
		const uint64 meshlet_triangle_buffer_size{static_mesh_header.meshletTriangleCount * sizeof(uint8)};
		const uint64 material_buffer_size{static_mesh_header.materialCount * sizeof(AssetID)};

		if (!in_file.good() || base_header.payloadSize != (sizeof(ToastedStaticMeshHeader) + vertex_buffer_size + meshlet_buffer_size + meshlet_vertex_buffer_size +
														   meshlet_triangle_buffer_size + material_buffer_size))
			return false;

		p_out_payload.vertices.resize(static_mesh_header.vertexCount);
		p_out_payload.meshlets.resize(static_mesh_header.meshletCount);
		p_out_payload.meshletVertices.resize(static_mesh_header.meshletVertexCount);
		p_out_payload.meshletTriangles.resize(static_mesh_header.meshletTriangleCount);
		p_out_payload.materialIds.resize(static_mesh_header.materialCount);
		p_out_payload.boundingSphere = static_mesh_header.boundingSphere;

		#define TSTE_READ_INTO(__buffer_size, __buffer) do { if (__buffer_size > 0ull)\
		{\
		in_file.read(reinterpret_cast<char *>(__buffer.data()), static_cast<std::streamsize>(__buffer_size));\
		if (!in_file.good())\
		return false;\
		} } while (false)

		TSTE_READ_INTO(vertex_buffer_size, p_out_payload.vertices);
		TSTE_READ_INTO(meshlet_buffer_size, p_out_payload.meshlets);
		TSTE_READ_INTO(meshlet_vertex_buffer_size, p_out_payload.meshletVertices);
		TSTE_READ_INTO(meshlet_triangle_buffer_size, p_out_payload.meshletTriangles);
		TSTE_READ_INTO(material_buffer_size, p_out_payload.materialIds);

		#undef TSTE_READ_INTO

		return true;
	}

	auto prefab_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedPrefabPayload &p_payload) -> bool
	{
		const auto &nodes{p_payload.nodes};

		uint64 stream_size{0ull};
		for (const PrefabNode &node: nodes)
		{
			stream_size += sizeof(ToastedPrefabNode);
			stream_size += node.name.size();
			stream_size += node.materialOverrides.size() * sizeof(AssetID);
		}

		Vector<uint8> node_stream;
		node_stream.resize(stream_size);

		uint64     offset{0ull};
		const auto append_bytes{
			[&node_stream, &offset](const void *p_src, uint64 p_bytes) -> void
			{
				if (p_bytes == 0ull)
					return;
				std::memcpy(node_stream.data() + offset, p_src, p_bytes);
				offset += p_bytes;
			}
		};

		for (const PrefabNode &node: nodes)
		{
			const ToastedPrefabNode toasted_node{
				.parentIndex = node.parentIndex,
				.nameLength = static_cast<uint32>(node.name.size()),
				.materialOverrideCount = static_cast<uint32>(node.materialOverrides.size()),
				.flags = static_cast<uint8>(node.flags),
				.translation = node.translation,
				.orientation = node.orientation,
				.scale = node.scale,
				.meshId = node.meshId,
				.pointLightColour = node.pointLightColour,
				.pointLightIntensity = node.pointLightIntensity
			};

			append_bytes(&toasted_node, sizeof(ToastedPrefabNode));
			append_bytes(node.name.data(), node.name.size());
			append_bytes(node.materialOverrides.data(), node.materialOverrides.size() * sizeof(AssetID));
		}

		const ToastedPrefabHeader prefab_header{.nodeCount = static_cast<uint32>(nodes.size())};

		const ToastedAssetBaseHeader base_header{
			.magic = static_cast<uint32>(EToastedAssetMagic::ePrefab),
			.version = c_ddcVersion,
			.assetId = p_id,
			.payloadSize = sizeof(ToastedPrefabHeader) + node_stream.size()
		};

		const Array<std::span<const uint8>, 3u> data{
			std::span<const uint8>{reinterpret_cast<const uint8 *>(&base_header), sizeof(base_header)},
			std::span<const uint8>{reinterpret_cast<const uint8 *>(&prefab_header), sizeof(prefab_header)},
			std::span<const uint8>{node_stream.data(), node_stream.size()}
		};

		return ddc_write_atomic(p_dst_path, data);
	}

	auto prefab_binary_deserialise(const std::filesystem::path &p_src_path, DecodedPrefabPayload &p_out_payload) -> bool
	{
		std::ifstream in_file{p_src_path, std::ios::in | std::ios::binary};
		if (!in_file.is_open())
			return false;

		ToastedAssetBaseHeader base_header{};
		in_file.read(reinterpret_cast<char *>(&base_header), sizeof(ToastedAssetBaseHeader));
		if (!in_file.good() || base_header.magic != TST_ENUM_VAL(EToastedAssetMagic::ePrefab) || base_header.version != c_ddcVersion || base_header.payloadSize < sizeof(
				ToastedPrefabHeader))
		{
			return false;
		}

		ToastedPrefabHeader prefab_header{};
		in_file.read(reinterpret_cast<char *>(&prefab_header), sizeof(prefab_header));
		if (!in_file.good())
			return false;

		const uint64  stream_size{base_header.payloadSize - sizeof(ToastedPrefabHeader)};
		Vector<uint8> node_stream(stream_size);
		if (stream_size > 0ull)
		{
			in_file.read(reinterpret_cast<char *>(node_stream.data()), static_cast<std::streamsize>(stream_size));
			if (!in_file.good())
				return false;
		}

		p_out_payload.nodes.clear();
		p_out_payload.nodes.reserve(prefab_header.nodeCount);

		uint64 cursor{0ull};
		for (uint32 i{0u}; i < prefab_header.nodeCount; ++i)
		{
			if (cursor + sizeof(ToastedPrefabNode) > stream_size)
				return false;

			ToastedPrefabNode src_node{};
			std::memcpy(&src_node, node_stream.data() + cursor, sizeof(src_node));
			cursor += sizeof(src_node);

			const uint64 overrides_bytes{static_cast<uint64>(src_node.materialOverrideCount) * sizeof(AssetID)};
			if (cursor + src_node.nameLength + overrides_bytes > stream_size)
				return false;

			PrefabNode node{};
			node.parentIndex         = src_node.parentIndex;
			node.translation         = src_node.translation;
			node.orientation         = src_node.orientation;
			node.scale               = src_node.scale;
			node.meshId              = src_node.meshId;
			node.pointLightColour    = src_node.pointLightColour;
			node.pointLightIntensity = src_node.pointLightIntensity;
			node.flags               = static_cast<EPrefabNodeFlags>(src_node.flags);

			if (src_node.nameLength > 0u)
			{
				node.name.assign(reinterpret_cast<const char *>(node_stream.data() + cursor), src_node.nameLength);
				cursor += src_node.nameLength;
			}

			if (src_node.materialOverrideCount > 0u)
			{
				node.materialOverrides.resize(src_node.materialOverrideCount);
				std::memcpy(node.materialOverrides.data(), node_stream.data() + cursor, overrides_bytes);
				cursor += overrides_bytes;
			}

			p_out_payload.nodes.push_back(std::move(node));
		}

		return cursor == stream_size;
	}

	auto environment_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedEnvironmentPayload &p_payload) -> bool
	{
		// TODO: Look into ktxTexture2_WriteToStream()
		uint8 *          skybox_ktx_data{nullptr};
		uint64           skybox_ktx_data_size{0ull};
		ktx_error_code_e error_code{ktxTexture2_WriteToMemory(p_payload.skyboxKtx, &skybox_ktx_data, &skybox_ktx_data_size)};
		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to write skybox ktx texture to ddc binary");
			TST_FREE(skybox_ktx_data);
			return false;
		}

		uint8 *diffuse_irradiance_ktx_data{nullptr};
		uint64 diffuse_irradiance_ktx_data_size{0ull};
		error_code = ktxTexture2_WriteToMemory(p_payload.diffuseIrradianceKtx, &diffuse_irradiance_ktx_data, &diffuse_irradiance_ktx_data_size);
		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to write diffuse irradiance ktx texture to ddc binary");
			TST_FREE(skybox_ktx_data);
			TST_FREE(diffuse_irradiance_ktx_data);
			return false;
		}

		const ToastedAssetBaseHeader base_header{
			.magic = TST_ENUM_VAL(EToastedAssetMagic::eEnvironment),
			.version = c_ddcVersion,
			.assetId = p_id,
			.payloadSize = sizeof(ToastedEnvironmentHeader) + skybox_ktx_data_size + diffuse_irradiance_ktx_data_size
		};

		const ToastedEnvironmentHeader environment_header{.skyboxPayloadSize = skybox_ktx_data_size, .diffuseIrradiancePayloadSize = diffuse_irradiance_ktx_data_size};

		const Array<std::span<const uint8>, 4u> file_data{
			std::span{reinterpret_cast<const uint8 *>(&base_header), sizeof(ToastedAssetBaseHeader)},
			std::span{reinterpret_cast<const uint8 *>(&environment_header), sizeof(ToastedEnvironmentHeader)},
			std::span{skybox_ktx_data, skybox_ktx_data_size},
			std::span{diffuse_irradiance_ktx_data, diffuse_irradiance_ktx_data_size},
		};

		const bool out_success{ddc_write_atomic(p_dst_path, file_data)};
		// Free the temporary ktx binary data because it is now written to the file
		TST_FREE(diffuse_irradiance_ktx_data);
		TST_FREE(skybox_ktx_data);
		return out_success;
	}

	auto environment_binary_deserialise(const std::filesystem::path &p_src_path, DecodedEnvironmentPayload &p_out_payload) -> bool
	{
		std::ifstream in_file{p_src_path, std::ios::in | std::ios::binary};
		if (!in_file.is_open())
			return false;

		ToastedAssetBaseHeader base_header{};
		in_file.read(reinterpret_cast<char *>(&base_header), sizeof(ToastedAssetBaseHeader));
		if (!in_file.good() || base_header.magic != TST_ENUM_VAL(EToastedAssetMagic::eEnvironment) || base_header.version != c_ddcVersion || base_header.payloadSize <
			sizeof(ToastedEnvironmentHeader))
		{
			return false;
		}

		ToastedEnvironmentHeader environment_header{};
		in_file.read(reinterpret_cast<char *>(&environment_header), sizeof(ToastedEnvironmentHeader));
		if (!in_file.good() || base_header.payloadSize != (sizeof(ToastedEnvironmentHeader) + environment_header.skyboxPayloadSize + environment_header.
														   diffuseIrradiancePayloadSize))
			return false;

		uint8 *skybox_ktx_data{static_cast<uint8 *>(TST_MALLOC(environment_header.skyboxPayloadSize))};

		if (environment_header.skyboxPayloadSize > 0ull)
		{
			in_file.read(reinterpret_cast<char *>(skybox_ktx_data), static_cast<std::streamsize>(environment_header.skyboxPayloadSize));
			if (!in_file.good())
				return false;
		}

		ktx_error_code_e error_code{
			ktxTexture2_CreateFromMemory(skybox_ktx_data, environment_header.skyboxPayloadSize, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &p_out_payload.skyboxKtx)
		};

		TST_FREE(skybox_ktx_data);

		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to create ktx texture for skybox map from ddc binary");
			return false;
		}

		uint8 *diffuse_irradiance_ktx_data{static_cast<uint8 *>(TST_MALLOC(environment_header.diffuseIrradiancePayloadSize))};

		if (environment_header.diffuseIrradiancePayloadSize > 0ull)
		{
			in_file.read(reinterpret_cast<char *>(diffuse_irradiance_ktx_data), static_cast<std::streamsize>(environment_header.diffuseIrradiancePayloadSize));
			if (!in_file.good())
				return false;
		}

		error_code = ktxTexture2_CreateFromMemory(diffuse_irradiance_ktx_data, environment_header.diffuseIrradiancePayloadSize, KTX_TEXTURE_CREATE_ALLOC_STORAGE,
												  &p_out_payload.diffuseIrradianceKtx);

		TST_FREE(diffuse_irradiance_ktx_data);

		if (error_code != KTX_SUCCESS)
		{
			TST_LOG_ERROR("Failed to create ktx texture for diffuse irradiance map from ddc binary");
			return false;
		}

		return true;
	}
}
