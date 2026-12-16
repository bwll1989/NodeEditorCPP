# 手册截图清单（放这里即可被文档自动引用）

用户手册的截图统一放本目录（PNG），文件名必须与手册中的引用一致。
拍完后无需改 markdown——手册里的图片引用已按下列文件名写好，图放进来自动生效。

> 推荐工具：`python tools/manual_screenshot.py actions.json`
> （驱动已启动的 MergeLink 自动点击/截图，动作脚本写法见该文件头部注释）
> 放这里的图会被 `build_mkdocs.py` 构建时自动拷入站点。

## 清单（按手册引用顺序）

| 文件名 | 用于 | 场景 |
|--------|------|------|
| main-overview.png | interface-tour / index | 主界面全景（打开示例工程后） |
| dock-float.png | interface-tour | 面板拖拽停靠示意 |
| dock-tabs.png | interface-tour | 标签组合并状态 |
| splash.png | getting-started | 启动画面 |
| recover-dialog.png | getting-started | 恢复自动保存对话框（若截到黑图请删除引用） |
| settings-general.png | getting-started / settings | 设置-常规页 |
| quick-start-finished.png | quick-start | 完成的播放链路成品图 |
| node-create-menu.png | quick-start / node-editor | 画布右键三栏创建菜单（悬停节点出说明） |
| node-help-popup.png | node-editor（如拆分） | 创建菜单底部说明栏 |
| node-wire.png | quick-start | 两节点已连线 |
| node-connect.png | node-editor | 连线状态 |
| node-props.png | quick-start / node-editor | 选中节点后的属性面板 |
| node-locked.png | node-editor | 编辑模式锁定对比 |
| node-library.png | node-categories | 节点库面板 |
| media-library.png | media-library | 媒体库面板（有素材） |
| import-video-dialog.png | media-library | 导入视频三选对话框 |
| timeline-overview.png | timeline | 时间轴面板 |
| timeline-toolbar.png | timeline | 时间轴工具栏（可裁剪放大） |
| timeline-clips.png | timeline | 多轨道片段排布 |
| preview-canvas.png | preview-canvas | 预览画布内容 |
| preview-contextmenu.png | preview-canvas | 3D 模式右键菜单 |
| console.png | console-scheduler | 终端显示面板 |
| schedule-task.png | console-scheduler | 计划任务面板（含编辑任务弹窗） |
| external-control.png | external-control | （可选）外控示意图 |
| web-console.png | web-console | 浏览器打开 127.0.0.1:8992 |
| web-console-layout.png | web-console | 网页卡片布局 |
| settings-artnet.png | artnet | 设置 Artnet 页 |
| settings-osc.png | osc-mqtt | 设置 OSC 页 |
| settings-mqtt.png | osc-mqtt（可选） | 设置 MQTT 页 |
| settings-license.png | license | 设置授权页 |
| plugins-manager.png | plugins | 插件管理器窗口 |
| menu-file.png … menu-about.png | interface-tour（可选） | 各菜单展开 |

## 拍摄建议

- 应用窗口最大化、深色主题（与现有节点文档截图风格统一即可）；
- 分辨率保持一致（建议 2560x1440 或 1920x1080 缩放 100%）；
- 打开 `example/Audio Play` 等示例工程让界面有内容；
- 菜单/对话框尽量带上下文（局部裁剪也行，保持清晰）。
