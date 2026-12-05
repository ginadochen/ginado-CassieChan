# 2026-12-03 · 阶段四：新版机器猫风格圆手短手臂与大沉孔防脱落锁紧（3D 打印模型）

- **发布对象**：`hardware/3d-models`（拓竹 Bambu Lab X2D 3D 打印件） + 项目文档
- **影响文件**：
  - `hardware/3d-models/generate_models.py`
  - `hardware/3d-models/stl/doraemon_arm.stl`
  - `hardware/3d-models/stl/doraemon_arm_shaft.stl`、`hardware/3d-models/stl/doraemon_arm_hand.stl`
  - `hardware/3d-models/stl/doraemon_arm_cap.stl`
  - `hardware/3d-models/previews/doraemon_arm_preview.png`、`parts_overview.png`、`xiaoge_assembly_preview.png`、`l8_pedestal_preview.png`
  - `hardware/3d-models/README.md`
  - `docs/releases/README.md`

---

## 核心改动

### 1. 新增机器猫风格圆手短手臂（彻底告别双面胶脱落）
针对实车试装中旧版小手臂因外侧孔偏小（`Ø 4.2 mm` 螺丝刀难以伸入）且缺乏机械压紧台阶、依赖双面胶在车内颠簸高温下易脱落的问题，在 [generate_models.py](../../hardware/3d-models/generate_models.py) 新增 `build_doraemon_arm()` 与 `build_doraemon_arm_cap()`：
- **全新机器猫短圆手造型（左右 100% 对称）**：
  - 臂身升级为短小顺滑的 **`Ø 12.8 mm` 圆柱臂**（底弧采用 C1 平滑过渡至 `11.2 mm` 贴床面，最大悬垂角仅 `12.5°` 免支撑），前端衔接饱满的 **`Ø 17.0 mm` 机器猫圆球手**（手/臂直径比约 `1.33×`）；
  - 轴心到手尖总长收束至 **`32.9 mm`**（整件外包络 `39.3 × 17.0 × 15.7 mm`），较旧版更短小 Q 萌，垂手离地与 L8 中控屏间隙更充裕，单只仅约 **`3.3 g`**，且左右完全对称（切片克隆 ×2 即可）。
- **加大螺丝刀开孔 + 一体阶梯锁紧台（零双面胶防脱落）**：
  - 外侧螺丝刀操作沉孔由 `Ø 4.2 mm` 大幅扩至 **`Ø 7.8 mm`**（带 `0.5 mm` 入口倒角），普通十字螺丝刀及批头可毫无阻力直插；
  - 沉孔底部内置 **`1.0 mm` 实心锁紧台阶 + `Ø 2.4 mm` M2 螺丝过孔**，拧紧 MG90S 中心 M2 螺丝时螺丝头直接压紧手臂与内嵌黑色单臂舵盘，一粒螺丝同时锁死臂体、舵盘与金属齿轴，彻底无需双面胶；
  - 舵盘内槽沿用拓竹 X2D 实测验证公差（`Ø 8.6 mm` 轴套 + `17.4 mm` 渐变长槽 `7.3→5.4 mm`），与圆球手实体零干涉。
- **双色可选 + 可选卡扣装饰圆盖**：
  - 同步输出同坐标原点的双色拆分件 `doraemon_arm_shaft.stl` + `doraemon_arm_hand.stl`，方便拓竹 X2D 双喷嘴直接打印「蓝胳膊 + 纯白圆球手」；
  - 新增可选 `doraemon_arm_cap.stl`（`Ø 7.52 mm` 摩擦插销 + 倒角平顶盖，单颗约 `0.1 g`，免支撑直打），按需扣入遮蔽外侧 `Ø 7.8 mm` 螺丝孔。

### 2. 渲染预览升级与打印文档同步
- 升级 [generate_models.py](../../hardware/3d-models/generate_models.py) 渲染管线为定向光着色（Lambertian Shading），新增细节与锁紧剖面图 [doraemon_arm_preview.png](../../hardware/3d-models/previews/doraemon_arm_preview.png)，并同步刷新 `parts_overview.png`、`xiaoge_assembly_preview.png` 与 `l8_pedestal_preview.png`；
- 更新 [hardware/3d-models/README.md](../../hardware/3d-models/README.md) 文件清单、拓竹 Bambu Studio 单色/双色切片参数及新版零胶水锁紧装机步骤（保留旧版 `cute_arm_left/right.stl` 作为历史备选）。

---

## 验证与实测数据
- 运行 `python hardware/3d-models/generate_models.py`，全部 **12 个 STL** 均一次通过水密校验（`WATERTIGHT OK`）：
  - `doraemon_arm.stl`：`39.3 × 17.0 × 15.7 mm`，`vol = 5.92 cm³`（约 `3.3 g`），`tris = 14160`；
  - `doraemon_arm_shaft.stl`：`31.2 × 12.8 × 13.6 mm`，`vol = 3.40 cm³`（约 `1.9 g`），`tris = 8400`；
  - `doraemon_arm_hand.stl`：`17.0 × 17.0 × 15.7 mm`，`vol = 2.52 cm³`（约 `1.4 g`），`tris = 5760`；
  - `doraemon_arm_cap.stl`：`8.5 × 8.5 × 5.4 mm`，`vol = 0.25 cm³`（约 `0.1 g`），`tris = 768`；
- 目视检查 `doraemon_arm_preview.png`、`parts_overview.png` 与 `xiaoge_assembly_preview.png`：圆柱臂与圆球手接缝锐利无穿模、内侧舵盘槽与 `Ø 7.8 mm` / `Ø 2.4 mm` 阶梯锁紧孔位清晰对齐、整机挥手与垂手间隙充足。

---

## 已知观察 / 待跟进
- MG90S 原装中心螺丝多为 `M2 × 4 mm`（穿过 `1.0 mm` 锁紧台阶 + 舵盘约 `1.3 mm` 后可咬合金属齿轴约 `1.7 mm` ≈ 4 圈螺纹），若实装手头有 `M2 × 5 mm` 或 `M2 × 6 mm` 螺丝可获得更深咬合；
- 打印完成实装后可按实际卡扣松紧微调 `build_doraemon_arm_cap(r_stem=3.76)`。

---

## 回滚方式
- 删除新增的 `doraemon_arm*.stl` 与 `doraemon_arm_preview.png`，并通过 `git checkout` 回退 `hardware/3d-models/generate_models.py`、`hardware/3d-models/README.md` 及预览图即可恢复上一版本（旧版 `cute_arm_left/right.stl` 仍在库中保留）。
