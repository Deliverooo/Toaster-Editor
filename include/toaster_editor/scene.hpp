#pragma once

#include <entt/entt.hpp>

#include "light_environment.hpp"
#include "asset/asset.hpp"

namespace toaster::rnd
{
	struct TransformManager;
}

namespace tste
{
	struct EditorAssetManager;
	using Registry = entt::basic_registry<entt::entity, STLAllocator<entt::entity> >;

	struct Scene
	{
		TST_DEPENDS(EditorAssetManager*, assetMngr);
		TST_DEPENDS(rnd::TransformManager*, transformMngr);

		String   name;
		Registry registry;

		LightEnvironment       lightEnvironment;
		EnvironmentAssetHandle currentEnvironment;
	};

	auto scene_create(Scene &p_out_scene, EditorAssetManager &p_asset_mngr, rnd::TransformManager *p_transform_mngr, StringView p_name = "New_Scene") -> void;
	auto scene_destroy(Scene &p_scene) -> void;

	auto scene_set_environment(Scene &p_scene, EnvironmentAssetHandle p_environment) -> void;

	auto entity_create(Scene &p_scene) -> entt::entity;
	auto entity_destroy(Scene &p_scene, entt::entity p_entity) -> void;

	template<typename TComponent, typename... TArgs>
	auto entity_add_component(Scene &p_scene, entt::entity p_entity, TArgs &&... p_args) -> TComponent &
	{
		return p_scene.registry.emplace<TComponent>(p_entity, std::forward<TArgs>(p_args)...);
	}

	template<typename TComponent>
	auto entity_get_component(Scene &p_scene, entt::entity p_entity) -> TComponent &
	{
		return p_scene.registry.get<TComponent>(p_entity);
	}

	auto entity_attach_child(Scene &p_scene, entt::entity p_parent, entt::entity p_child) -> void;
	auto entity_remove_child(Scene &p_scene, entt::entity p_parent, entt::entity p_child) -> void;

	auto entity_get_world_transform(Scene &p_scene, entt::entity p_entity) -> math::Matrix;
}
