#pragma once

#include "front/camera.h"
#include "sim/types.h"

namespace sf::front {

struct WorldRenderStyle;

// D9 武器技能实体渲染
// 只读取 World 中 POD 技能实体与角色颜色（可叠加 WorldRenderStyle 的本地玩家颜色覆盖），
// 不修改模拟状态；调用方须在帧绘制期间调用。
void DrawSkillEntities(const World& world, float alpha, const Camera& cam,
                       const WorldRenderStyle* style = nullptr);

} // namespace sf::front
