#pragma once

#include <toast_gpu/fwd.hpp>
#include <toast_math/math_vector.hpp>

#include "tste_common.hpp"

namespace tste
{
	#define TSTE_MESH_PIXEL_STAGES(__name)  enum class __name : uint8 { eMesh = 0u, ePixel = 1u, eMax = 2u }

	TSTE_MESH_PIXEL_STAGES(EOITResolveShaderStage);
	TSTE_MESH_PIXEL_STAGES(ESkyboxShaderStage);
	TSTE_MESH_PIXEL_STAGES(ECompositeShaderStage);

	#undef TSTE_MESH_PIXEL_STAGES

	enum class EUnlinkedShaderType : uint8
	{
		eEquirectangularToCubemapCS     = 0u,
		eDiffuseIrradianceConvolutionCS = 1u,
		eObjectCullingCS                = 2u,
		eDepthPreMS                     = 3u,
		eStaticMeshTS                   = 4u,
		eStaticMeshMS                   = 5u,
		eStaticMeshOpaquePS             = 6u,
		eStaticMeshTransparentPS        = 7u,
		eMax                            = 8u
	};

	#pragma region push datas

	struct EquirectangularToCubemapPushData
	{
		uint32 inEquirectangularMapSlot;
		uint32 outCubemapSlot;
		uint32 samplerSlot;
	};

	struct DiffuseIrradianceConvolutionPushData
	{
		uint32 environmentMapSlot;
		uint32 diffuseIrradianceMapSlot;
		uint32 samplerSlot;
	};

	struct ObjectCullingPushData
	{
		uintptr cameraBuffer;
		uintptr objectDataBuffer;
		uintptr transformBuffer;
		uintptr meshMetadataBuffer;
		uintptr indirectBuffer;
		uintptr countBuffer;

		uint32 activeObjectCount;
	};

	struct StaticMeshPushData
	{
		uintptr camera;
		uintptr objectBuffer;
		uintptr materialBuffer;
		uintptr transformBuffer;
		uintptr meshMetadataBuffer;
		uintptr materialTableBuffer;
		uintptr pointLightBuffer;
		uintptr indirectBuffer;

		uintptr      oitStorage;
		math::Float2 screenResolution;

		uint32 diffuseIrradianceMapHeapSlot;
		uint32 samplerId;

		uint32 isTransparentPass;
		uint32 activePointLightCount;
	};

	#pragma endregion

	// Represents all the shaders ever needed by OEX. Loaded once at startup
	struct ShaderLibrary
	{
		// These shaders are linked, so they are in separate arrays
		TST_EARRAY(gpu::ShaderHandle, EOITResolveShaderStage) oitResolveShaders;
		TST_EARRAY(gpu::ShaderHandle, ESkyboxShaderStage)     skyboxShaders;
		TST_EARRAY(gpu::ShaderHandle, ECompositeShaderStage)  compositeShaders;

		// These shaders are unlinked, so they are in one big array for batch creation
		TST_EARRAY(gpu::ShaderHandle, EUnlinkedShaderType) shaders;
	};

	#undef TSTE_SHADER_ARRAY

	auto shader_library_create(ShaderLibrary &p_out_library, gpu::GPUContext *p_gpu_ctx) -> void;
	auto shader_library_destroy(ShaderLibrary &p_library, gpu::GPUContext *p_gpu_ctx) -> void;
}
