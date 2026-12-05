# 2026-12-03 · 阶段四：理想 L8 专用一体化中控台底座（3D 打印模型 v1 → v2 实车迭代）

- **发布对象**：`hardware/3d-models`（拓竹 Bambu Lab X2D 3D 打印件）
- **影响文件**：
  - `hardware/3d-models/generate_models.py`
  - `hardware/3d-models/stl/l8_dash_pedestal.stl`
  - `hardware/3d-models/previews/l8_pedestal_preview.png`
  - `hardware/3d-models/README.md`
  - `docs/releases/README.md`

---

## 核心改动

### 1. v1 首版打样与实车验证发现
- 结合 L8 中控屏后方墨镜夹位实测（纵深 `80 mm`）完成首版 `l8_dash_pedestal.stl` 打印与实车装调：
  - **实测一次通过**：4 孔乐高 `2780` 快拆孔（`Ø 5.05 mm`，`32 × 48 mm`）、后置 `Unit 8Servos` 隐形舱（`55.6 × 24.6 mm`）以及底部 `80.0 mm` 贴地纵深全部严丝合缝；
  - **发现两项需优化点**：
    1. 核对尺子原图确认 StackChan K151 灰色底座真实外径为标准乐高 `6 × 7` 格 = **`48.0 × 56.0 mm`**（v1 内仓 `47.6 × 56.4 mm` 左右偏窄 `0.4 mm` 导致底座卡在围边上方）；
    2. 实车比划反馈 `15.0 mm` 承台（总高 `18.0 mm`）偏高，可进一步做低趴贴合。

### 2. v2 低趴精准版迭代升级（`build_l8_pedestal()`）
- **内仓放宽至顺滑直落**：底座内仓由 `47.6 × 56.4 mm` 精准扩至 **`49.2 × 57.2 mm`**（相对 `48.0 × 56.0 mm` 实机四周各留 `0.6 mm` 顺滑间隙），外部总宽仍维持紧凑 `59.0 mm`（左右围壁厚 `4.9 mm`）；
- **低趴减高 4.5 mm**：
  - 承台高度从 `15.0 mm` 降至 **`11.0 mm`**，防急刹浅围边精简为 **`2.5 mm`**，底座总高从 `18.0 mm` 降至 **`13.5 mm`**（克重由 `30.7 g` 轻量化至 **`22.7 g`**）；
  - 底部贴胶浅槽优化为 `0.4 mm`（2 层），后舱底板同步下沉至 `1.6 mm`，`Unit 8Servos` 放入后顶面仅 **`13.1 mm`**，依然低于小歌背部 Type-C 口（中心 `~16.8 mm`、弯头下沿 `~13.5 mm`），保持错层无干涉；
  - 4 个乐高 `2780` 孔深维持完整 **`9.0 mm`**（`Z = 2.0..11.0 mm`），完全满足 `7.9 mm` 半销深度。
- **保留全部 v1 实测满分结构**：
  - 底部贴地纵深经前后 45° 免支撑倒角精准收束在 **`79.8 mm`**（严丝合缝匹配 L8 墨镜夹 8 cm 位）；
  - `Unit 8Servos` 后舱（`55.6 × 24.6 mm`）、左右 `16.6 mm` 双端通口与后壁左侧双扎带锚定槽保持不变，走线统一向左（主驾侧）引出。

---

## 验证与实测数据
- 运行 `python hardware/3d-models/generate_models.py` 全部 12 个 STL 一次通过水密校验：
  - `l8_dash_pedestal.stl`（v2）：`59.0 × 84.8 × 13.5 mm`（底面贴合面 `59.0 × 79.8 mm`），`vol = 40.68 cm³`（约 `22.7 g`），`tris = 1888`，`WATERTIGHT OK`；
- 目视检查更新后的 [l8_pedestal_preview.png](../../hardware/3d-models/previews/l8_pedestal_preview.png)：低趴比例自然协调，4 孔对齐与后舱错层避让清晰无干涉。

---

## 已知观察 / 待跟进
- 冬季样件可用 PLA Matte 快速打样验证，夏季长期车内暴晒场景建议改用黑色/深灰 ASA 或 ABS 打印。

---

## 回滚方式
- 通过 `git checkout` 回退 `hardware/3d-models/generate_models.py` 后重新运行 `python hardware/3d-models/generate_models.py` 即可恢复 v1 尺寸。
