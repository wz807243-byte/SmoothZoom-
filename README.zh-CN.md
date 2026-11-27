# SmoothZoom

<p align="center">
  <strong>专为 Windows 10/11 打造的 60~144Hz 超轻量 GPU 锐化 + 无损混合桌面缩放工具</strong><br/>
  重点面向 <strong>Codex（OpenAI Codex）</strong>、<strong>反重力（Google Antigravity）</strong>、<strong>VS Code</strong>、<strong>Cursor</strong> 等 Electron / AI 编程桌面客户端与浏览器，实现满帧丝滑且清晰锐利的鼠标中心缩放。
</p>

<p align="center">
  <a href="./README.md">English</a> | <strong>简体中文</strong>
</p>

<p align="center">
  <img alt="Platform" src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0ea5e9?style=flat-square"/>
  <img alt="Stack" src="https://img.shields.io/badge/C%2B%2B20-Win32%20%2B%20DXGI%20%2B%20D3D11-38bdf8?style=flat-square"/>
  <img alt="Idle CPU" src="https://img.shields.io/badge/空闲%20CPU-0.0%25-22c55e?style=flat-square"/>
  <img alt="Binary Size" src="https://img.shields.io/badge/单文件便携版-~1.8%20MB-64748b?style=flat-square"/>
  <img alt="License" src="https://img.shields.io/badge/License-MIT-blue?style=flat-square"/>
</p>

---

## 为什么做 SmoothZoom？

在日常使用 **Codex**、**反重力（Antigravity）**、**VS Code**、**Cursor** 等基于 Electron / Chromium 的 AI 编程客户端时：
- 客户端内部禁用了触摸屏双指无损缩放；
- 应用自带的 `Ctrl + = / -` 会触发重型 DOM 重排，只有 5~10 FPS 的顿挫感；
- Windows 自带放大镜要么双线性发虚，要么非整数倍像素锯齿明显。

**SmoothZoom** 采用纯 **C++20 + 原生 Win32 + DXGI/D3D11** 混合渲染架构，完美解决上述痛点：
1. **在 Codex / 反重力（Antigravity）/ VS Code / 桌面软件中**：默认走 **DXGI 桌面复制 + D3D11 GPU 锐化后端**（16 采样抗振铃 Catmull-Rom 双三次 + **AMD FidelityFX CAS** 自适应锐化），60~144Hz 亚像素满帧平滑，代码与文字清晰锐利、不发虚无锯齿，且放大过程指针纹丝不动。
2. **在 Chrome / Edge / Firefox / PDF / Figma 中**：默认走 **Windows 虚拟双指无损捏合（`PT_TOUCH`）**，**100% 不降分辨率**、60~144Hz 丝滑缩放，并带边界无缝换手与防漂移光标自动归位。
3. **极简轻量 & 反作弊安全**：静态链接单文件 `.exe`（约 `1.8 MB`），空闲 **0.0% CPU / 0.0% GPU**，不挂全局键盘钩子；支持在 **Apex Legends** 等游戏或指定软件运行（含后台运行）时自动卸载鼠标钩子并关闭缩放，退出后自动恢复。

---

## 引擎模式对比

| 引擎 / 后端 | 适用软件 | 帧率 | 文字清晰度 | 说明 |
| --- | --- | --- | --- | --- |
| **无损双指捏合 (`PT_TOUCH`)** | Chrome / Edge / Firefox / 照片 / PDF / Figma / Office | **60~144Hz** | **100% 原生矢量无损** | 松指后自动归位光标，杜绝左上角漂移 |
| **DXGI + D3D11 GPU 锐化** *(默认全局后端)* | **Codex**、**反重力 (Antigravity)**、VS Code、Cursor、桌面及任意软件 | **60~144Hz** | **抗振铃双三次 + FidelityFX CAS** | 亚像素顺滑、零指针抖动；托盘一键可关闭并释放全部显存 |
| **Windows Magnification API** *(轻量原生后端)* | 任意桌面 / 窗口 | **60~144Hz** | 点对点锐利 / 双线性 | 极低显存占用、原生光标映射、内置最小二乘指针防抖稳像 |
| **应用内分档矢量缩放** *(默认关闭，按需开启)* | Electron / IDE / JetBrains / 微信 | 分档重排 | **100% 原生矢量** | 托盘按需勾选开启（`Ctrl+=/−` 与防回环 `Ctrl+滚轮`） |

---

## 核心特性

- **一键开关 DXGI + D3D11 GPU 锐化后端**：
  - 采用 DirectComposition + `WDA_EXCLUDEFROMCAPTURE` 穿透防回环层，绝无套娃鬼影。
  - 支持 4 档 FidelityFX CAS 锐化强度（`0.00 关闭` / `0.45 柔和` / `0.75 均衡推荐` / `1.00 强力`）。
  - 托盘顶部一键取消勾选即可彻底关闭 DXGI/D3D11 并释放全部显存，瞬间切回轻量 Windows Magnification API。
- **自定义触发键（支持鼠标侧键）**：
  - 预设支持 `Ctrl + Alt`（默认）、`鼠标侧键1 (后退)`、`鼠标侧键2 (前进)`、`Alt`、`Win`、`Ctrl + Win`、`Ctrl + Shift`，也支持弹窗自定义录制任意键盘组合键或鼠标侧键。
  - 鼠标侧键支持智能短按/长按区分：按住侧键滚轮缩放时不触发前进/后退，单独轻点侧键自动还原正常前进/后退。
- **4 种视野跟随模式**：
  - `连续比例跟随`（推荐，缩放时鼠标与画面 1:1 对齐）、`鼠标居中跟随`、`触边推动跟随`、**`关闭跟随 (Fixed)`（视野固定，仅缩放时以鼠标为锚点）**。
- **全链路防抖与零指针抖动**：
  - 滚轮微动连跳/反向回弹防抖 + 鼠标光学微抖死区；`Ctrl+Alt+滚轮` 零假按键注入，杜绝编辑器光标闪烁。
- **游戏/软件运行自动关闭与恢复（反作弊友好）**：
  - 内置 **Apex Legends**（`r5apex.exe`、`r5apex_dx12.exe`）、CS2、Valorant、PUBG、守望先锋、原神等默认名单，支持托盘图形弹窗从运行中程序快速添加、手动输入或浏览 `.exe`。
  - 仅调用 `CreateToolhelp32Snapshot` 监控进程列表（**绝不 `OpenProcess` 游戏进程**），只要目标进程在运行（无论前台还是后台），自动卸载鼠标钩子与快捷键；游戏退出后 2 秒内自动恢复。
- **中英双语界面（默认 English）**：
  - 托盘菜单 `Language` / `语言 (Language)` 内一键实时切换 `English` 与 `简体中文`，无需重启。

---

## 快速使用

1. 前往 [Releases](../../releases) 页面下载 **`SmoothZoom-v1.6.0-win64-portable.zip`** 并解压。
2. 双击运行 **`SmoothZoom.exe`**，右下角系统托盘会出现天蓝色放大镜图标（首次运行自动在同目录生成 `config.ini`）。
3. **默认操作**：
   - `Ctrl + Alt + 鼠标滚轮`：以鼠标为中心实时平滑放大 / 缩小。
   - `Ctrl + Alt + 0`（或左键单击绿色托盘图标）：平滑复位回 `1.0x`。
   - `Ctrl + Alt + =` / `Ctrl + Alt + -`：键盘分档放大 / 缩小。
   - 右键点击托盘图标可一键切换 GPU 锐化后端、跟随模式、触发键、锐化强度、游戏自动关闭名单及界面语言（`Language` → `简体中文` / `English`）。

> **关于 Windows SmartScreen / 杀毒提示说明**：本工具为个人开源项目，未购买商业代码签名证书，且使用了低级鼠标钩子（`WH_MOUSE_LL`）监听滚轮缩放，首次运行可能弹出 Windows SmartScreen 提示。所有官方 Release 均由本仓库 **GitHub Actions** 从公开源码自动编译并附带 `SHA256SUMS.txt`，也可自行本地编译。

---

## 本地编译（MinGW-w64 + CMake + Ninja）

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure -V
```

---

## 适用场景与关键词

`Codex` · `OpenAI Codex` · `反重力` · `Antigravity` · `Google Antigravity` · `VS Code` · `Cursor` · `Electron 缩放` · `Windows 丝滑放大` · `DXGI` · `D3D11` · `FidelityFX CAS` · `无损捏合`

## 开源协议

[MIT License](./LICENSE)
