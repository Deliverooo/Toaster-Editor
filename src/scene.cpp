#include "toaster_editor/scene.hpp"

#include <toast_render/transform.hpp>

#include "toaster_editor/components.hpp"
#include "toaster_editor/asset/editor_asset_manager.hpp"

namespace tste
{
	auto scene_create(Scene &p_out_scene, EditorAssetManager &p_asset_mngr, rnd::TransformManager *p_transform_mngr, StringView p_name) -> void
	{
		p_out_scene.assetMngr     = &p_asset_mngr;
		p_out_scene.transformMngr = p_transform_mngr;

		p_out_scene.name               = p_name;
		p_out_scene.currentEnvironment = p_asset_mngr.builtinAssets.defaultEnvironment;
		environment_asset_acquire(p_asset_mngr, p_out_scene.currentEnvironment);

		light_env_create(p_out_scene.lightEnvironment, p_asset_mngr.desc.gpuCtx);

		p_out_scene.registry.on_destroy<PrefabInstanceComponent>().connect<+[](Scene &p_scene, entt::entity p_entity) -> void
		{
			auto &pic{p_scene.registry.get<PrefabInstanceComponent>(p_entity)};
			if (pic.prefab)
				prefab_asset_release(*p_scene.assetMngr, pic.prefab);
		}>(p_out_scene);

		p_out_scene.registry.on_destroy<StaticMeshComponent>().connect<+[](Scene &p_scene, entt::entity p_entity) -> void
		{
			auto &smc{p_scene.registry.get<StaticMeshComponent>(p_entity)};
			if (smc.staticMesh)
				static_mesh_asset_release(*p_scene.assetMngr, smc.staticMesh);
		}>(p_out_scene);

		p_out_scene.registry.on_destroy<GPUTransformComponent>().connect<+[](Scene &p_scene, entt::entity p_entity) -> void
		{
			auto &gpu_tc{p_scene.registry.get<GPUTransformComponent>(p_entity)};
			if (gpu_tc.transformId != UINT32_MAX)
				rnd::transform_destroy(p_scene.transformMngr, gpu_tc.transformId);
		}>(p_out_scene);
	}

	auto scene_destroy(Scene &p_scene) -> void
	{
		environment_asset_release(*p_scene.assetMngr, p_scene.currentEnvironment);

		light_env_destroy(p_scene.lightEnvironment, p_scene.assetMngr->desc.gpuCtx);

		p_scene.registry.clear();
	}

	auto scene_set_environment(Scene &p_scene, EnvironmentAssetHandle p_environment) -> void
	{
		environment_asset_release(*p_scene.assetMngr, p_scene.currentEnvironment);
		environment_asset_acquire(*p_scene.assetMngr, p_environment);
		p_scene.currentEnvironment = p_environment;
	}

	auto entity_create(Scene &p_scene) -> entt::entity
	{
		return p_scene.registry.create();
	}

	auto entity_destroy(Scene &p_scene, entt::entity p_entity) -> void
	{
		p_scene.registry.destroy(p_entity);
	}

	auto entity_attach_child(Scene &p_scene, entt::entity p_parent, entt::entity p_child) -> void
	{
		auto &child_hc{p_scene.registry.get_or_emplace<HierarchyComponent>(p_child)};
		auto &parent_hc{p_scene.registry.get_or_emplace<HierarchyComponent>(p_parent)};

		child_hc.parent = p_parent;
		parent_hc.children.push_back(p_child);
	}

	auto entity_remove_child(Scene &p_scene, entt::entity p_parent, entt::entity p_child) -> void
	{
		auto &child_hc{p_scene.registry.get_or_emplace<HierarchyComponent>(p_child)};
		auto &parent_hc{p_scene.registry.get_or_emplace<HierarchyComponent>(p_parent)};

		child_hc.parent = entt::null;
		std::erase(parent_hc.children, p_child);
	}

	auto entity_get_world_transform(Scene &p_scene, entt::entity p_entity) -> math::Matrix
	{
		math::Matrix transform{XMMatrixIdentity()};
		entt::entity parent{entity_get_component<HierarchyComponent>(p_scene, p_entity).parent};
		if (parent != entt::null)
			transform = entity_get_world_transform(p_scene, parent);

		return transform * entity_get_component<TransformComponent>(p_scene, p_entity).getTransform();
	}
}
