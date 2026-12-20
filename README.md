# 7X_AutoLOD_Plunges_UE5.8.4or-Blender5.3.1
用于减低模型面数的插件（UE5.8.4或Blender）

## 7X Auto LOD 1.1.0

两个插件均支持批量处理静态网格。默认每批共用 19,999 个三角面的预算，也可以选择 10,000 或 5,000。单击预设只会修改预算。

| 平台 | 安装包 | 源码 |
| --- | --- | --- |
| Unreal Engine 5.8.4 · Windows x64 | [下载 UE 插件 ZIP](https://github.com/Ginge7X/7X_AutoLOD_Plunges_UE5.8.4or-Blender5.3.1/raw/refs/heads/main/Downloads/7X_AutoLOD_UE5.8.4_Win64_1.1.0.zip) | [C++ 源码](UnrealEngine/7X_AutoLOD) |
| Blender 5.3.1 | [下载 Blender 扩展 ZIP](https://github.com/Ginge7X/7X_AutoLOD_Plunges_UE5.8.4or-Blender5.3.1/raw/refs/heads/main/Downloads/7X_AutoLOD_Blender_1.1.0.zip) | [Python 源码](Blender/sevenx_auto_lod) |

## Unreal Engine

1. 关闭编辑器，将 UE 安装包解压到工程的 `Plugins` 目录，确认文件路径为 `Plugins/7X_AutoLOD/7X_AutoLOD.uplugin`。升级时只保留一个版本。
2. 打开工程，点击工具栏的 **7X 减面**，或使用 **工具 → 7X Auto LOD → 打开减面面板**。面板可浮动或停靠。
3. 选中关卡中的静态网格 Actor，设置总三角面数，点击 **简化并切换选中 Actor**。保留原始资产，可切回原件。

UE 按唯一资产计算预算，允许手动设置超过 19,999 的数值。新低模沿用原材质，不重新烘焙贴图。更多选项见 [UE 使用说明](UnrealEngine/7X_AutoLOD/README.md)。

## Blender

1. 在 **编辑 → 偏好设置 → 插件 → 从磁盘安装** 中选择 Blender 安装包，无需解压。
2. 在三维视图按 N 打开 **7X** 侧栏，选择预设或手动输入上限，最高为 19,999。
3. 点击 **7X 导入并自动减面**，或在物体模式多选模型后点击 **减面选中网格**。

原件会在场景中隐藏。自动烘焙支持标准 Principled BSDF 基础色与法线。请检查低模的轮廓、材质和 UV，再保存文件。
