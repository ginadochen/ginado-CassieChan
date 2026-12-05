# 陈小歌云端大脑 · 阿里云函数计算 FC 3.0（香港）+ OSS + 火山引擎版

> 零第三方 npm 依赖（Node.js 20+ 原生），承载 **知乎早报 / 创作周报 / 随车深度调研 / 公开战斗声浪座舱** 全套云端服务，与业务生产 ECS **完全物理/权限/网络隔离**。

## 为什么这套最稳？
- **不碰现有业务 ECS**：独立 Serverless 产品，零共享 CPU/内存/磁盘/公网 IP/Nginx；
- **抗攻击 & 防刷账单**：无 Linux 宿主/SSH 暴露 + 最小权限 RAM 角色（仅可读写单个 OSS 桶）+ FC 最大实例数锁死 `2~3` + 入口 `X-Api-Key` / Host 白名单 / 4.5MB 包体硬上限 + 每日全站调研上限；
- **香港免备案直连**：使用自定义域名（例如 `car.ginado.ai`），香港直连火山引擎 ASR/TTS 与知乎直答，低延迟稳定输出。

---

## 第一步：火山引擎控制台确认开通极速 ASR（2 分钟）

1. 登录 [火山引擎豆包语音控制台](https://console.volcengine.com/speech/app)。
2. 优先在**你已有豆包 TTS 的同一个语音应用**下，找到 **「大模型录音文件识别（极速版）」**（Resource ID：`volc.bigasr.auc_turbo`），点击开通/确认已启用：
   - 如果和豆包 TTS 在**同一个应用**下，部署时**无需新增 ASR Key**，代码会自动复用 `DOUBAO_API_KEY`（或 `DOUBAO_APP_ID` + `DOUBAO_ACCESS_TOKEN`）；
   - 如果开在了**新应用**下，记下新应用的 API Key（或 App ID + Access Token），在 FC 环境变量里填 `VOLC_ASR_API_KEY`（或 `VOLC_ASR_APP_ID` + `VOLC_ASR_ACCESS_TOKEN`）即可。

---

## 第二步：阿里云香港创建 OSS + 最小权限 RAM 角色（5 分钟）

### 2.1 创建香港 OSS Bucket
1. 打开阿里云 **对象存储 OSS**，地域选 **中国（香港）`cn-hongkong`**。
2. 新建 Bucket（例如 `xiaoge-car-data`，全局唯一）：
   - 读写权限：**私有**（严禁开公共读）
   - 存储类型：标准存储
3. 在该 Bucket → **数据管理 → 生命周期** 新建两条自动清理规则（替代原 CF KV TTL）：
   - 规则 1：前缀 `research/items/` 与 `research/mp3/` → **30 天后删除**（注意**不要**填整个 `research/`，否则会误删索引 `research/index.json`）；
   - 规则 2：前缀 `quota/`、`cache/`、`debug/` → **2 天后删除**。

### 2.2 创建最小权限 RAM 角色（彻底隔离其他业务）
1. 打开阿里云 **RAM 访问控制 → 权限策略 → 创建权限策略（脚本编辑）**，命名为 `XiaogeOssMinimalPolicy`（把 `<YOUR_BUCKET>` 替换成你的桶名）：
   ```json
   {
     "Version": "1",
     "Statement": [
       {
         "Effect": "Allow",
         "Action": ["oss:GetObject", "oss:PutObject", "oss:DeleteObject"],
         "Resource": [
           "acs:oss:*:*:<YOUR_BUCKET>",
           "acs:oss:*:*:<YOUR_BUCKET>/*"
         ]
       }
     ]
   }
   ```
2. 进入 **RAM → 角色 → 创建角色**，选择「云服务 → 函数计算」，命名为 `XiaogeFcOssRole`，并仅绑定上面的 `XiaogeOssMinimalPolicy`。

---

## 第三步：一键打包并部署到阿里云 FC 3.0（香港）

### 3.1 本地打包代码 ZIP（零依赖，仅约 30 KB）
在仓库根目录下执行打包命令（打包生成本地 `src/cloud-aliyun/xiaoge-fc.zip`，已 gitignore 不入库）：
```powershell
tar -a -c -f src/cloud-aliyun/xiaoge-fc.zip -C src/cloud-aliyun package.json src
```

### 3.2 在 FC 3.0 控制台创建 Web 函数
1. 打开 **函数计算 FC 3.0**，左上角地域切换为 **中国（香港）**。
2. 点击 **创建函数 → Web 函数**：
   - 函数名称：`xiaoge-car-brain`
   - 运行环境：**Node.js 20**
   - 代码上传方式：**通过 ZIP 包上传代码** → 上传刚才生成的 `xiaoge-fc.zip`
   - 启动命令：`node src/server.js`
   - 监听端口：`9000`
3. 进入函数 **配置** 页签，按下面填好：
   - **资源规格**：内存 `512 MB`、CPU `0.35 核`、执行超时时间 `60 秒`、单实例并发度 `10`
   - **权限 → 函数角色**：选择刚才建的 `XiaogeFcOssRole`
   - **弹性管理 / 实例限流（⚠️ 防攻击防刷钱核心）**：
     - **最大实例数**设为 **`3`**（即使遭 CC 攻击也绝不扩容刷爆账单）
   - **环境变量**（全量清单）：

| 变量名 | 必填 | 示例 / 说明 |
|---|---|---|
| `OSS_BUCKET` | 是 | 你的香港 OSS 桶名（如 `xiaoge-car-data`） |
| `OSS_REGION` | 建议 | `oss-cn-hongkong` |
| `OSS_INTERNAL` | 建议 | `true`（同区走内网，免流量费、延迟毫秒级） |
| `ZHIHU_ACCESS_SECRET` | 是 | 原知乎开放平台 Access Secret |
| `DOUBAO_API_KEY` | 是 | 原豆包语音 API Key（同应用下自动复用于火山极速 ASR + 豆包 TTS 3.0） |
| `VOLC_ASR_API_KEY` | 可选 | 仅当火山 ASR 开在独立应用时填写（或填 `VOLC_ASR_APP_ID` + `VOLC_ASR_ACCESS_TOKEN`） |
| `VOLC_ASR_RESOURCE_ID` | 可选 | 默认 `volc.bigasr.auc_turbo`（极速版） |
| `RESEARCH_KEY` | 是 | 深度调研口令（**建议新生成 32 位以上随机串**） |
| `REFRESH_KEY` | 是 | 管理员刷新与调试口令（32 位以上随机串） |
| `RESEARCH_DAILY_LIMIT` | 建议 | `30`（全站每日调研硬熔断上限） |
| `ALLOWED_ORIGINS` | 建议 | `https://car.ginado.ai`（多域名用逗号分隔） |
| `ALLOWED_HOSTS` | 建议 | `car.ginado.ai`（先测试完再加，防扫描 FC 默认域名） |

4. **配置定时触发器**（在「触发器 → 创建触发器 → 定时触发器」新建两条）：
   - 早报触发器：Cron `0 30 23 * * *`（UTC 23:30 = 北京 07:30），触发消息 `{"which":"morning"}`
   - 周报触发器：Cron `0 0 0 * * *`（UTC 00:00 = 北京 08:00），触发消息 `{"which":"creator"}`
5. **费用兜底**：在阿里云「费用与成本 → 预算管理」给函数计算配一条 **月度 20 元告警**。

---

## 第四步：绑定自定义域名 & HTTPS（避坑重点！）

1. 为函数绑定独立自定义域名（例如 **`car.ginado.ai`**）。
2. 在 FC 3.0 左侧 **域名管理 → 添加自定义域名**：
   - 域名：`car.ginado.ai`
   - 路由配置：路径 `/*` → 函数 `xiaoge-car-brain`
   - HTTPS：上传免费 DV 证书（阿里云数字证书管理服务免费领，或 Let's Encrypt），开启「强制 HTTPS」。
3. 到域名 DNS 服务商添加 `CNAME` 记录指向 FC 提供的香港公网 CNAME 地址：
   - **⚠️ 如果域名 DNS 托管在 Cloudflare，务必关闭橙色云朵，设为灰色「仅 DNS（DNS only）」！** 否则流量依然绕 Cloudflare，搬迁无效。

---

## 第五步：逐项验收 & 小歌固件一键切流

### 5.1 云端接口逐项验收（把 `<REFRESH_KEY>` 和 `<RESEARCH_KEY>` 换成你的真实值）
```powershell
# 1. 健康检查
curl.exe -s https://car.ginado.ai/healthz

# 2. 检查环境、OSS 内网读写、火山 ASR/TTS 配置
curl.exe -s -H "X-Refresh-Key: <REFRESH_KEY>" "https://car.ginado.ai/api/debug?step=envinfo"
curl.exe -s -H "X-Refresh-Key: <REFRESH_KEY>" "https://car.ginado.ai/api/debug?step=oss"
curl.exe -s -H "X-Refresh-Key: <REFRESH_KEY>" "https://car.ginado.ai/api/debug?step=asr"
curl.exe -s -H "X-Refresh-Key: <REFRESH_KEY>" "https://car.ginado.ai/api/debug?step=tts"

# 3. 手动生成一次早报并验证拉取
curl.exe -s -X POST -H "X-Refresh-Key: <REFRESH_KEY>" -H "Content-Type: application/json" -d "{\"which\":\"morning\"}" https://car.ginado.ai/api/refresh

# 4. 测试随车深度调研（文字提问）
curl.exe -s -X POST -H "X-Api-Key: <RESEARCH_KEY>" -H "Content-Type: application/json" -d "{\"query\":\"理想L8高速胎压打多少合适\"}" https://car.ginado.ai/api/research
```

### 5.2 小歌固件切换（只改两行）
修改本地 [src/car-firmware/main/local_config.h](../car-firmware/main/local_config.h)：
```cpp
#define CAR_API_BASE_URL    "https://car.ginado.ai"
#define CAR_API_KEY         "<你的新 RESEARCH_KEY>"
```
重新编译烧录上车实测即可。

---

## 日常维护一键命令（无需进网页控制台）
```powershell
# 1. 本地冒烟测试
node src/cloud-aliyun/test/smoke.test.mjs

# 2. 改完代码后 3 秒一键打包并推送到阿里云香港 FC 3.0
node src/cloud-aliyun/scripts/deploy.mjs

# 3. 修改 .env.local 后一键同步环境变量并验收
node src/cloud-aliyun/scripts/sync-env.mjs

# 4. 每 80 天一键全自动续签 Let's Encrypt 90 天证书并部署到 FC 3.0（免 Cloudflare Token）
node src/cloud-aliyun/scripts/renew-ssl.mjs
```
