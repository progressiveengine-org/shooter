// SPDX-License-Identifier: AGPL-3.0-only
#include "render/hero_entity_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/geometries.h"
#endif

namespace shooter::render {

const char* heroEntityKindKey(HeroEntityKind kind) noexcept {
  switch (kind) {
    case HeroEntityKind::RiftLeviathan:
      return "rift_leviathan";
    case HeroEntityKind::SlagGolem:
      return "slag_golem";
    case HeroEntityKind::PolarBear:
      return "polar_bear";
    case HeroEntityKind::Yeti:
      return "yeti";
    case HeroEntityKind::CorruptedFactoryBot:
      return "corrupted_factory_bot";
    case HeroEntityKind::FpvFiberDrone:
      return "fpv_fiber_drone";
    case HeroEntityKind::UnionMech:
      return "union_mech";
  }
  return "rift_leviathan";
}

const char* heroEntityKindRelPath(HeroEntityKind kind) noexcept {
  switch (kind) {
    case HeroEntityKind::RiftLeviathan:
      return "mobs/rift_leviathan.glb";
    case HeroEntityKind::SlagGolem:
      return "mobs/slag_golem.glb";
    case HeroEntityKind::PolarBear:
      return "mobs/polar_bear.glb";
    case HeroEntityKind::Yeti:
      return "mobs/yeti.glb";
    case HeroEntityKind::CorruptedFactoryBot:
      return "robots/corrupted_factory_bot.glb";
    case HeroEntityKind::FpvFiberDrone:
      return "robots/fpv_fiber_drone.glb";
    case HeroEntityKind::UnionMech:
      return "robots/union_mech.glb";
  }
  return "mobs/rift_leviathan.glb";
}

#if SH_HAS_PROGRESSIVE_ENGINE

namespace {

using GroupPtr = std::shared_ptr<fs::Group>;

bool isGlowMaterialName(const std::string& name) {
  return name.find("glow") != std::string::npos ||
         name.find("optic") != std::string::npos ||
         name.find("floodlight") != std::string::npos ||
         name.find("led") != std::string::npos ||
         name.find("arc") != std::string::npos ||
         name.find("core") != std::string::npos;
}

}  // namespace

void HeroEntity3DRenderer::init(const std::shared_ptr<fs::Scene>& scene) {
  if (!scene) {
    return;
  }
  if (root_) {
    clear();
  }
  scene_ = scene;
  root_ = fs::make<fs::Group>();
  root_->name = "hero_entities_3d_root";
  scene_->add(root_);
}

void HeroEntity3DRenderer::clear() {
  for (auto& [id, rig] : rigs_) {
    if (rig.root) {
      rig.root->removeFromParent();
    }
  }
  rigs_.clear();
  if (root_) {
    root_->removeFromParent();
    root_.reset();
  }
}

bool HeroEntity3DRenderer::registerHeroGlbBytes(HeroEntityKind kind,
                                                const fs::Bytes& glb_bytes,
                                                std::string* why) {
  if (glb_bytes.empty()) {
    if (why != nullptr) {
      *why = "empty hero GLB payload";
    }
    return false;
  }
  fs::gltf::HierarchyModel model;
  if (!fs::gltf::parseGlbHierarchy(glb_bytes, model, why)) {
    return false;
  }
  auto maker = [](const fs::MaterialParams& plain,
                  const fs::gltf::Material& gm) -> fs::MaterialPtr {
    fs::MaterialParams p = plain;
    p.shininess = std::clamp((1.0 - gm.roughness) * 95.0, 10.0, 120.0);
    return fs::phong(p);
  };
  fs::gltf::BuiltHierarchy built = fs::gltf::buildHierarchy(model, maker);
  if (!built.root) {
    if (why != nullptr) {
      *why = "buildHierarchy returned null root for hero GLB";
    }
    return false;
  }
  glb_templates_[static_cast<std::uint8_t>(kind)] = std::move(built);
  return true;
}

std::size_t HeroEntity3DRenderer::loadHeroModelsFromModelsDir(
    const std::string& assets_models_dir) {
  if (assets_models_dir.empty()) {
    return 0u;
  }
  namespace fs_path = std::filesystem;
  std::error_code ec;
  if (!fs_path::exists(assets_models_dir, ec)) {
    return 0u;
  }
  std::size_t loaded = 0u;
  for (std::size_t i = 0; i < kHeroEntityKindCount; ++i) {
    const HeroEntityKind kind = static_cast<HeroEntityKind>(i);
    const fs_path::path p = fs_path::path(assets_models_dir) / heroEntityKindRelPath(kind);
    if (!fs_path::is_regular_file(p, ec)) {
      continue;
    }
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) {
      continue;
    }
    const auto sz = in.tellg();
    if (sz <= 0) {
      continue;
    }
    fs::Bytes bytes(static_cast<std::size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), sz)) {
      continue;
    }
    if (registerHeroGlbBytes(kind, bytes, nullptr)) {
      ++loaded;
    }
  }
  return loaded;
}

bool HeroEntity3DRenderer::hasHeroGlb(HeroEntityKind kind) const noexcept {
  return glb_templates_.find(static_cast<std::uint8_t>(kind)) != glb_templates_.end();
}

HeroEntity3DRenderer::HeroRig HeroEntity3DRenderer::buildRig(HeroEntityKind kind,
                                                             std::uint32_t entity_id) {
  HeroRig rig{};
  rig.kind = kind;
  rig.root = fs::make<fs::Group>();
  rig.root->name = std::string("hero_rig_") + heroEntityKindKey(kind) + "_" +
                   std::to_string(entity_id);
  rig.root->rotation.order(fs::Euler::YXZ);
  rig.root->frustumCulled = false;
  rig.body = fs::make<fs::Group>();
  rig.body->name = "hero_body";
  rig.body->rotation.order(fs::Euler::YXZ);
  rig.root->add(rig.body);

  const auto it = glb_templates_.find(static_cast<std::uint8_t>(kind));
  if (it != glb_templates_.end() && it->second.root) {
    fs::gltf::BuiltHierarchy cloned =
        fs::gltf::cloneHierarchy(it->second, [](const std::string&) { return true; });
    if (cloned.root) {
      rig.uses_glb = true;
      rig.root->userData["uses_glb"] = 1.0;
      rig.body->add(cloned.root);

      auto find_node = [&](const char* name) -> GroupPtr {
        const auto nit = cloned.nodes.find(name);
        return (nit != cloned.nodes.end()) ? nit->second : nullptr;
      };
      rig.limb_l = find_node("limb_l");
      rig.limb_r = find_node("limb_r");
      rig.leg_l = find_node("leg_rl");
      rig.leg_r = find_node("leg_rr");
      rig.weakpoint = find_node("weakpoint_glow");

      if (kind == HeroEntityKind::CorruptedFactoryBot) {
        rig.limb_l = find_node("bot_arm_l");
        rig.limb_r = find_node("bot_arm_r");
      } else if (kind == HeroEntityKind::UnionMech) {
        rig.limb_l = find_node("mech_arm_l");
        rig.limb_r = find_node("mech_arm_r");
        rig.leg_l = find_node("mech_leg_l");
        rig.leg_r = find_node("mech_leg_r");
      } else if (kind == HeroEntityKind::FpvFiberDrone) {
        rig.props[0] = find_node("prop_fl");
        rig.props[1] = find_node("prop_fr");
        rig.props[2] = find_node("prop_rl");
        rig.props[3] = find_node("prop_rr");
      }

      // Iterative stack walk to collect cloned materials for FLIR & phase glow.
      std::vector<const fs::Object3D*> stack;
      stack.push_back(cloned.root.get());
      while (!stack.empty()) {
        const fs::Object3D* cur = stack.back();
        stack.pop_back();
        if (cur == nullptr) {
          continue;
        }
        if (cur->isMesh()) {
          if (const auto* mesh = dynamic_cast<const fs::Mesh*>(cur);
              mesh != nullptr && mesh->material) {
            const fs::Material* raw = mesh->material.get();
            bool seen = false;
            for (const auto& existing : rig.materials) {
              if (existing.material.get() == raw) {
                seen = true;
                break;
              }
            }
            if (!seen) {
              MaterialSlot slot{};
              slot.material = mesh->material;
              slot.base_color.copy(mesh->material->color);
              slot.base_emissive.copy(mesh->material->emissive);
              slot.base_emissive_intensity = mesh->material->emissiveIntensity;
              slot.is_glow = isGlowMaterialName(mesh->material->name);
              rig.materials.push_back(std::move(slot));
            }
          }
        }
        for (const auto& child : cur->children) {
          if (child) {
            stack.push_back(child.get());
          }
        }
      }
      return rig;
    }
  }

  // Lightweight fallback silhouette if GLB has not streamed in yet on Web.
  fs::MaterialParams mp{};
  mp.color = fs::Color(0x64748bu);
  mp.shininess = 24.0;
  auto fallback_mat = fs::phong(mp);
  fallback_mat->name = "hero_fallback_mat";
  auto box = fs::make<fs::Mesh>(fs::boxGeometry(0.9, 1.8, 0.9), fallback_mat);
  box->position.set(0.0, 0.9, 0.0);
  rig.body->add(box);
  MaterialSlot slot{};
  slot.material = fallback_mat;
  slot.base_color.copy(fallback_mat->color);
  slot.base_emissive.copy(fallback_mat->emissive);
  slot.base_emissive_intensity = fallback_mat->emissiveIntensity;
  rig.materials.push_back(std::move(slot));
  return rig;
}

void HeroEntity3DRenderer::sync(const std::vector<HeroEntityVisualState>& entities,
                                bool thermal_active,
                                double elapsed_s,
                                double /*dt_s*/) {
  if (!root_) {
    return;
  }

  std::unordered_set<std::uint32_t> alive_ids;
  alive_ids.reserve(entities.size());
  for (const auto& e : entities) {
    alive_ids.insert(e.entity_id);
  }
  for (auto it = rigs_.begin(); it != rigs_.end();) {
    if (alive_ids.find(it->first) == alive_ids.end()) {
      if (it->second.root) {
        it->second.root->removeFromParent();
      }
      it = rigs_.erase(it);
    } else {
      ++it;
    }
  }

  for (const auto& e : entities) {
    auto it = rigs_.find(e.entity_id);
    if (it == rigs_.end() || it->second.kind != e.kind ||
        it->second.uses_glb != hasHeroGlb(e.kind)) {
      if (it != rigs_.end() && it->second.root) {
        it->second.root->removeFromParent();
      }
      HeroRig fresh = buildRig(e.kind, e.entity_id);
      root_->add(fresh.root);
      it = rigs_.insert_or_assign(e.entity_id, std::move(fresh)).first;
    }

    HeroRig& rig = it->second;
    rig.root->position.set(e.position.x, e.position.y, e.position.z);
    rig.root->rotation.set(0.0, e.yaw_rad, 0.0);
    const double sc = std::clamp(e.scale, 0.25, 4.0);
    rig.root->scale.set(sc, sc, sc);

    const double phase = e.anim_phase_rad;
    const double sway = std::sin(phase);
    const double telegraph = std::clamp(e.attack_telegraph, 0.0, 1.0);

    if (!e.alive) {
      rig.body->rotation.set(1.38, 0.0, 0.22);
      rig.body->position.set(0.0, 0.28, 0.0);
    } else {
      switch (e.kind) {
        case HeroEntityKind::RiftLeviathan: {
          const double breath = std::sin(elapsed_s * 1.9 + phase * 0.25);
          rig.body->position.set(0.0, 0.06 * breath, 0.0);
          rig.body->rotation.set(0.05 * breath - 0.16 * telegraph, 0.04 * sway, 0.03 * sway);
          if (rig.limb_l) {
            rig.limb_l->rotation.set(-0.65 * telegraph + 0.18 * sway, 0.0, 0.08 * telegraph);
          }
          if (rig.limb_r) {
            rig.limb_r->rotation.set(-0.65 * telegraph - 0.18 * sway, 0.0, -0.08 * telegraph);
          }
          if (rig.leg_l) {
            rig.leg_l->rotation.set(-0.14 * sway, 0.0, 0.0);
          }
          if (rig.leg_r) {
            rig.leg_r->rotation.set(0.14 * sway, 0.0, 0.0);
          }
          if (rig.weakpoint) {
            const double pulse = 1.0 + (0.06 + 0.07 * e.boss_phase) *
                                           std::sin(elapsed_s * (3.0 + e.boss_phase * 2.0));
            rig.weakpoint->scale.set(pulse, pulse, pulse);
          }
          break;
        }
        case HeroEntityKind::SlagGolem: {
          rig.body->position.set(0.0, 0.04 * std::abs(sway), 0.0);
          rig.body->rotation.set(0.04 - 0.14 * telegraph, 0.06 * sway, 0.05 * sway);
          if (rig.limb_l) {
            rig.limb_l->rotation.set(-0.72 * telegraph + 0.32 * sway, 0.0, 0.0);
          }
          if (rig.limb_r) {
            rig.limb_r->rotation.set(-0.72 * telegraph - 0.32 * sway, 0.0, 0.0);
          }
          if (rig.leg_l) {
            rig.leg_l->rotation.set(-0.24 * sway, 0.0, 0.0);
          }
          if (rig.leg_r) {
            rig.leg_r->rotation.set(0.24 * sway, 0.0, 0.0);
          }
          break;
        }
        case HeroEntityKind::PolarBear:
        case HeroEntityKind::Yeti: {
          rig.body->position.set(0.0, 0.03 * std::abs(sway), 0.0);
          rig.body->rotation.set(-0.10 * telegraph, 0.04 * sway, 0.03 * sway);
          if (rig.limb_l) {
            rig.limb_l->rotation.set(-0.52 * telegraph + 0.36 * sway, 0.0, 0.0);
          }
          if (rig.limb_r) {
            rig.limb_r->rotation.set(-0.52 * telegraph - 0.36 * sway, 0.0, 0.0);
          }
          if (rig.leg_l) {
            rig.leg_l->rotation.set(-0.34 * sway, 0.0, 0.0);
          }
          if (rig.leg_r) {
            rig.leg_r->rotation.set(0.34 * sway, 0.0, 0.0);
          }
          break;
        }
        case HeroEntityKind::CorruptedFactoryBot: {
          rig.body->position.set(0.0, 0.0, 0.0);
          rig.body->rotation.set(0.0, 0.12 * std::sin(elapsed_s * 1.6), 0.0);
          if (rig.limb_l) {
            rig.limb_l->rotation.set(-0.40 * telegraph + 0.20 * sway, 0.0, 0.0);
          }
          if (rig.limb_r) {
            rig.limb_r->rotation.set(-0.40 * telegraph - 0.20 * sway, 0.0, 0.0);
          }
          break;
        }
        case HeroEntityKind::FpvFiberDrone: {
          const double bob = 0.06 * std::sin(elapsed_s * 3.8 + phase);
          rig.body->position.set(0.0, bob, 0.0);
          rig.body->rotation.set(0.08 * std::sin(elapsed_s * 2.2), 0.0,
                                 0.07 * std::cos(elapsed_s * 1.9));
          for (int i = 0; i < 4; ++i) {
            if (rig.props[i]) {
              const double dir = (i % 2 == 0) ? 1.0 : -1.0;
              rig.props[i]->rotation.y = dir * elapsed_s * 34.0;
            }
          }
          break;
        }
        case HeroEntityKind::UnionMech: {
          rig.body->position.set(0.0, 0.05 * std::abs(sway), 0.0);
          rig.body->rotation.set(0.03 * std::sin(elapsed_s * 1.4), 0.05 * sway, 0.02 * sway);
          if (rig.leg_l) {
            rig.leg_l->rotation.set(0.28 * sway, 0.0, 0.0);
          }
          if (rig.leg_r) {
            rig.leg_r->rotation.set(-0.28 * sway, 0.0, 0.0);
          }
          if (rig.limb_l) {
            rig.limb_l->rotation.set(-0.35 * telegraph - 0.14 * sway, 0.0, 0.0);
          }
          if (rig.limb_r) {
            rig.limb_r->rotation.set(-0.22 * telegraph + 0.14 * sway, 0.0, 0.0);
          }
          break;
        }
      }
    }

    // Apply FLIR Thermal / Raid Boss Enrage / Hit-flash material overrides.
    const double boss_boost =
        (e.kind == HeroEntityKind::RiftLeviathan) ? (1.0 + 0.65 * (e.boss_phase - 1)) : 1.0;
    for (const auto& slot : rig.materials) {
      if (!slot.material) {
        continue;
      }
      if (thermal_active) {
        slot.material->emissive.setHex(slot.is_glow ? 0xfff3c4u : 0xff9a22u);
        slot.material->emissiveIntensity = slot.is_glow ? 2.8 : 1.45;
      } else if (e.hit_flash) {
        slot.material->emissive.setHex(0xffffffu);
        slot.material->emissiveIntensity = 1.2;
      } else if (slot.is_glow) {
        slot.material->emissive.copy(slot.base_emissive);
        const double flicker =
            (e.kind == HeroEntityKind::CorruptedFactoryBot)
                ? (0.65 + 0.45 * std::sin(elapsed_s * 18.0))
                : (0.90 + 0.25 * std::sin(elapsed_s * 4.5));
        slot.material->emissiveIntensity =
            std::max(1.2, slot.base_emissive_intensity) * boss_boost * flicker;
      } else {
        slot.material->color.copy(slot.base_color);
        slot.material->emissive.copy(slot.base_emissive);
        slot.material->emissiveIntensity = slot.base_emissive_intensity;
      }
    }
  }
}

const fs::Object3D* HeroEntity3DRenderer::entityRigNode(
    std::uint32_t entity_id) const noexcept {
  const auto it = rigs_.find(entity_id);
  return (it != rigs_.end()) ? it->second.root.get() : nullptr;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
