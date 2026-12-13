#pragma once

#include <entt/entity/entity.hpp>

#include "material_table.hpp"
#include "asset/asset.hpp"
#include "toast_math/math_vector.hpp"

namespace toaster::rnd
{
	struct StaticMesh;
	TST_DECLARE_HANDLE(StaticMesh,);

	using TransformID = uint32;
}

namespace tste
{
	struct StaticMeshComponent
	{
		StaticMeshAssetHandle staticMesh{nullptr};
		bool                  visible{true};
	};

	struct TransformComponent
	{
		math::Float3 translation{0.0f, 0.0f, 0.0f};
		math::Float4 orientation{g_XMIdentityR3.f};
		math::Float3 scale{1.0f, 1.0f, 1.0f};

		uint32 framesDirty{c_maxFramesInFlight}; // This is here because it is useful to be set to 3 when calling the set functions

		[[nodiscard]] auto XM_CALLCONV getTransform() const -> math::Matrix
		{
			math::Vector simd_translation{XMLoadFloat3(&translation)};
			math::Vector simd_orientation{XMLoadFloat4(&orientation)};
			math::Vector simd_scale{XMLoadFloat3(&scale)};

			math::Matrix transformation{XMMatrixTransformation(XMVectorZero(), XMVectorZero(), simd_scale, XMVectorZero(), simd_orientation, simd_translation)};
			return transformation;
		}

		[[nodiscard]] auto XM_CALLCONV getTranslation() const -> math::Vector { return XMLoadFloat3(&translation); }
		[[nodiscard]] auto XM_CALLCONV getOrientation() const -> math::Vector { return XMLoadFloat4(&orientation); }
		[[nodiscard]] auto XM_CALLCONV getScale() const -> math::Vector { return XMLoadFloat3(&scale); }

		auto XM_CALLCONV setTranslation(math::FVector p_translation) -> void
		{
			XMStoreFloat3(&translation, p_translation);
			framesDirty = c_maxFramesInFlight;
		}

		auto XM_CALLCONV setOrientation(math::FVector p_orientation) -> void
		{
			XMStoreFloat4(&orientation, p_orientation);
			framesDirty = c_maxFramesInFlight;
		}

		auto XM_CALLCONV setScale(math::FVector p_scale) -> void
		{
			XMStoreFloat3(&scale, p_scale);
			framesDirty = c_maxFramesInFlight;
		}
	};

	struct GPUTransformComponent
	{
		rnd::TransformID transformId{UINT32_MAX};
	};

	struct HierarchyComponent
	{
		entt::entity parent{entt::null};
		entt::entity firstChild{entt::null};
		entt::entity prevSibling{entt::null};
		entt::entity nextSibling{entt::null};
	};

	struct PrefabInstanceComponent
	{
		PrefabAssetHandle prefab{nullptr};
		bool              isInstantiated{false};
	};
}
