# ============================================================================
# ============================================================================
#  MediaDisplay/CMakeLists.txt —— 显示端独立程序 MergePlayer.exe（原 FlowDisplay）
#
#  收编适配（2026-11-12 从 MediaServer 迁入 Flow）：
#    * engine_core → MediaCore（收编 SHARED DLL，src/Common/MediaCore；
#      PUBLIC 传播 Poco/protobuf/FFmpeg 的头与链接，display 只需链它）；
#    * ms_poco_JSON → Poco::JSON（Flow 主工程 find_package 全套 Poco）；
#    * 输出独立布局 bin/display/（2026-11-13 恢复原 MS_OUT_DISPLAY 式隔离——
#      曾并入 bin/ 与主程序同址，显示端的 web/timelines/config/媒体库与
#      编辑端产物混居不便管理）。exe 移入 display/ 后 Windows 加载器不再
#      搜 bin/ 父目录，故 POST_BUILD 显式部署依赖 DLL（全部取 3rdParty
#      权威源，与构建序无关）：MediaCore/Poco/protobuf+abseil/FFmpeg/
#      portaudio/NDI。display 自含可整目录分发（显示节点部署形态）；
#    * config.display.example.ini 模板与 icons/display.ico 未随迁——图标改用
#      Flow 主程序 res/res.ico，config 模板段删除（IniConfig 内置默认兜底）。
#      运行时数据（config.ini/timelines//web//素材/媒体库）一律相对 exe
#      目录（ms::config::exeDirectory）——自动落 display/ 内，零代码改动。
#
#  角色对应（设计文档 §2.1）：
#    Player = 引擎 SLAVE：监听端口等待 Editor 接入（默认 17100）→ 收 scene →
#    锚点对齐 → 渲染自己的 screen → UDP 上报。零 Qt 依赖。
# ============================================================================

# ---- standalone 控制面（M2，收编自 MMC；Poco HTTP + JSON）-------------------
#  静态库：REST 控制面（时间轴文档/回放/素材库/MPCDI）+ 媒体库扫描上传。
#  C++20：include media/FfmpegMediaSource.hpp（atomic<shared_ptr> 特性）。
#  2026-11-13 更名 StandaloneBase（原 ms_standalone，与 BaseClass/TimeLineBase
#  命名逻辑统一；本地 standalone/ 目录名不变——include "standalone/xxx" 前缀
#  与 MediaCore 同名目录的消歧靠本地 include 置前，见文件尾注释）。
add_library(StandaloneBase STATIC
    standalone/http_server.cpp            # 骨架：分发/静态托管/CORS/起停
    standalone/discovery.cpp              # UDP 8993 设备发现应答（与 MergeLink 共用协议）
    standalone/standalone_api.cpp         # REST API：timelines/playback/status/library
    standalone/http_util.cpp              # 响应发送/MIME/请求体
    standalone/log_hub.cpp                # 日志枢纽（2026-11-24：stdout/stderr
                                          # 管道重定向→环形缓冲→/api/v1/logs）
    standalone/media_library.cpp          # 媒体库扫描/上传三段式
    standalone/mpcdi_service.cpp          # MPCDI 校准包服务（M4 收编自 MMC）
    standalone/mpcdi_service_session.cpp  # MPCDI 会话持久化/启动恢复
    standalone/license_gate.cpp           # 授权基座（2026-12-24：MPCDI 唯一授权
                                          # 点；零 Qt 动态加载 licensingclient）
    standalone/path_utf8.cpp              # UTF-8 路径往返
)
set_target_properties(StandaloneBase PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_link_libraries(StandaloneBase
    PUBLIC  MediaCore    # PlayerRuntime/TimelineRegistry/NodeController/装配器
            Poco::JSON   # 时间轴文档 DOM 解析（DLL 已在 bin/）
)
target_include_directories(StandaloneBase PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# 目标名 MergePlayer（无连字符）；用户可见产物 = MergePlayer.exe
add_executable(MergePlayer
    main.cpp
    PreviewWindowWin32.cpp  # Win32 GDI 输出预览窗口（soft 后端呈现路径；
                            #  GL 后端有自己的窗口——两窗互斥见 main.cpp）
    GlLoader.cpp            # 手写 WGL/GL 3.3 函数表（零第三方依赖）
    GlContextWGL.cpp        # GL 窗口 + 3.3 core 上下文（渲染线程创建）
    GlRenderer.cpp          # GL 合成后端（IComposeRenderer 实现）
    GlCudaInterop.cpp       # CUDA-GL 互操作（0 拷贝；无工具链=桩）
    merge-player.rc         # 应用图标（同目录 merge-player.ico——源图
                            # res/icons/merge-player.svg 经 Edge 渲染 +
                            # Pillow 多尺寸导出；2026-12-11 品牌改名）
)
set_target_properties(MergePlayer PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/display"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/display"
    # 品牌产物名（2026-12-11）：MergePlayer.exe
    OUTPUT_NAME "MergePlayer"
    # Windows 子系统（2026-11-24）：不再弹终端黑窗——全部运行日志经
    # log_hub（standalone/log_hub.cpp）重定向进网页「运行日志」窗口 +
    # exe/logs/display.log；终端调试用 --console 显式回显（attach 父控制台）。
    WIN32_EXECUTABLE TRUE)
# WIN32_EXECUTABLE 使 MSVC 链接 /SUBSYSTEM:WINDOWS（入口默认找 WinMain），
# 而本程序保持标准 main() 入口——显式指 CRT 启动入口 mainCRTStartup，
# main() 签名零改动（与 Flow 主程序 WIN32_EXECUTABLE 同款处理差异：
# 那边是 Qt 自带 wWinMain，这边纯 CRT）。
target_link_options(MergePlayer PRIVATE "/ENTRY:mainCRTStartup")
target_link_libraries(MergePlayer
    PRIVATE
        StandaloneBase  # standalone 控制面（引擎链经其 PUBLIC 传播）
        MediaCore       # 模型/时钟/网络/运行时（与编辑端同源）
        opengl32        # GL 1.1 经典函数直链（1.2+ 经 wglGetProcAddress）
        winmm           # timeBeginPeriod(1) 高精度定时器（同步 tick 节拍）
)
# include 歧义保险：本地 standalone/（REST 控制面）必须先于 MediaCore 的
# standalone/（PlayerRuntime 侧装配）——"standalone/xxx" 前缀两目录同名，
# 本地目录置前保证 standalone_api/mpcdi_service 解析到本目录。
target_include_directories(MergePlayer PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")

# ---- MergePlayerBench：显示端性能基准（2026-12-03 硬件选型依据）-------------
#  显示端播放功能全链基准测试：CPU（HapDecode/Snappy 解压/sws 转换/帧发布
#  拷贝，与 FfmpegMediaSource 同款调用）+ GPU（GlContextWGL 隐藏窗口 +
#  GlRenderer 同款着色器/混合/压缩纹理上传与离屏合成）。输出 CPU/GPU 评分
#  与硬件选型场景判定（控制台 + bench_result.json；退出码可脚本判定）。
#  零 MediaCore 依赖（部署机无 protobuf/Poco 负担，单 exe 即可评估硬件）；
#  复用 hap_codec（HapEncode 现场造真实比特流）与 FFmpeg swscale。
add_executable(MergePlayerBench
    bench/BenchMain.cpp    # 入口：参数/CPU 信息/评分汇总/JSON 报告
    bench/BenchCpu.cpp     # CPU 组：HAP 解码(串行/4路/8路/4K)+sws+发布拷贝
    bench/BenchGpu.cpp     # GPU 组：DXT/RGBA 上传 + 离屏多层合成
    GlLoader.cpp           # GL 函数表（与 MergePlayer 同源）
    GlContextWGL.cpp       # 隐藏窗口 GL 上下文（bench 离屏测试宿主）
    # 真实 .fap 素材解码基准（--fap 模式）：FapReader 与播放端同源，
    # 头文件无外部依赖、实现仅依赖 header-only 的 runtime/AssetPath.hpp
    "${CMAKE_SOURCE_DIR}/src/Common/MediaCore/fap/FapReader.cpp"
)
set_target_properties(MergePlayerBench PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/display"
    OUTPUT_NAME "MergePlayerBench")
# 控制台子系统（默认）——终端直跑收 stdout；结果另落 bench_result.json。
target_link_libraries(MergePlayerBench PRIVATE
    hap_codec              # HapEncode/HapDecode（与解码路径同源实现）
    opengl32               # GL 1.1 经典函数；1.2+ 经 GlLoader
    "${FFMPEG_LIB_DIRS}/swscale.lib"   # sws_scale（软解转换链同源）
    "${FFMPEG_LIB_DIRS}/avutil.lib")
target_include_directories(MergePlayerBench PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/src/Common/MediaCore")  # platform/ConsoleUtf8.hpp

# ---- CUDA Toolkit 可选探测（③阶段 0 拷贝；QUIET=缺失不致命）--------------
# 找到 → MS_HAS_CUDA 编译启用完整 interop 实现 + cudart_static 静态链接
#（运行机只需显卡驱动，无 cudart DLL 部署负担）；找不到 → 桩实现，
# 协商旗标自动回退 av_hwframe_transfer_data 下载路径（功能无损）。
find_package(CUDAToolkit QUIET)
if(CUDAToolkit_FOUND)
    target_compile_definitions(MergePlayer PRIVATE MS_HAS_CUDA=1)
    target_link_libraries(MergePlayer PRIVATE CUDA::cudart_static)
    message(STATUS "MergePlayer: CUDA ${CUDAToolkit_VERSION} interop 已启用（MS_HAS_CUDA）")
else()
    message(STATUS "MergePlayer: 未找到 CUDA Toolkit——0 拷贝走桩实现（回退下载路径）")
endif()

# ---- 运行 DLL：display/ 自含部署（2026-11-13 独立布局）----------------------
# exe 移出 bin/ 后加载器不再搜父目录——POST_BUILD 显式拷贝依赖 DLL（清单 =
# dumpbin /DEPENDENTS MergePlayer.exe + MediaCore.dll 实测，剔系统 DLL）。
# 全部取 3rdParty 权威源（源文件恒存在，与构建序无关；MediaCore 用生成器
# 表达式保证拷贝发生在其链接后）。display/ 目录因此可整目录独立分发。
set(MS_DISPLAY_RUNTIME_DIR "${CMAKE_BINARY_DIR}/bin/display")
add_custom_command(TARGET MergePlayer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        # MediaCore（引擎全链；生成器表达式绑定构建序）
        "$<TARGET_FILE:MediaCore>"
        # Poco（Foundation=基础 JSON=时间轴文档 DOM Net=HTTP 控制面）
        "${DEPENDS_DIR}/poco-1.15.3-all/install/bin/PocoFoundation.dll"
        "${DEPENDS_DIR}/poco-1.15.3-all/install/bin/PocoJSON.dll"
        "${DEPENDS_DIR}/poco-1.15.3-all/install/bin/PocoNet.dll"
        # protobuf/abseil（prebuilt DLL 模式；utf8 校验 DLL 随 protobuf 35.x）
        "${DEPENDS_DIR}/protobuf-35.1/install_msvc_prebuilt/bin/libprotobuf.dll"
        "${DEPENDS_DIR}/protobuf-35.1/install_msvc_prebuilt/bin/abseil_dll.dll"
        "${DEPENDS_DIR}/protobuf-35.1/install_msvc_prebuilt/bin/libutf8_range.dll"
        "${DEPENDS_DIR}/protobuf-35.1/install_msvc_prebuilt/bin/libutf8_validity.dll"
        # FFmpeg shared（解码/混音/缩放）
        "${DEPENDS_DIR}/ffmpeg-8.1.1-full_build-shared/bin/avcodec-62.dll"
        "${DEPENDS_DIR}/ffmpeg-8.1.1-full_build-shared/bin/avformat-62.dll"
        "${DEPENDS_DIR}/ffmpeg-8.1.1-full_build-shared/bin/avutil-60.dll"
        "${DEPENDS_DIR}/ffmpeg-8.1.1-full_build-shared/bin/swresample-6.dll"
        "${DEPENDS_DIR}/ffmpeg-8.1.1-full_build-shared/bin/swscale-9.dll"
        # 音频输出（PortAudio MME）
        "${DEPENDS_DIR}/portaudio/build/MSVC/lib/portaudio.dll"
        # licensingclient（授权 SDK C ABI，2026-12-24 MPCDI 授权门禁；根
        # CMakeLists 已定义权威源路径——与编辑端同一 DLL，整目录分发自含）
        "${LicenseSDK_RUNTIME_DLL}"
        # NDI DLL 不随 display 部署（2026-11-25 NDI 分发再退役：display
        # 无 NDI 调用路径（组播经 NetworkIngest/FFmpeg）+ MediaCore
        # /DELAYLOAD 延迟加载=永不加载）
        "${MS_DISPLAY_RUNTIME_DIR}"
    COMMENT "deploy MergePlayer runtime DLLs -> bin/display/"
    VERBATIM)

# ---- standalone 网页（缩水版 Editor：编排/媒体库/播放/设置）→ bin/display/web/
# StandaloneApi 以 exe 同目录 web/ 为静态根（web_dir=exe_dir+"/web"）——
# 目标目录跟 RUNTIME_OUTPUT_DIRECTORY 自动落到 display/web/。
# 文档内嵌截图（![...](img.png)）按相对 help/ 解析：把 docs/ 下的图片
# 一并复制到部署 help/，新增截图后重新 configure 即自动带上。
file(GLOB HELP_DOC_IMAGES
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.jpg"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.jpeg"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.gif"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.webp"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/*.svg")
set(HELP_IMAGE_COPY_CMDS "")
foreach(_img IN LISTS HELP_DOC_IMAGES)
    list(APPEND HELP_IMAGE_COPY_CMDS
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${_img}" "$<TARGET_FILE_DIR:MergePlayer>/web/help/")
endforeach()
add_custom_command(TARGET MergePlayer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/standalone/web"
        "$<TARGET_FILE_DIR:MergePlayer>/web"
    # 帮助页 = standalone/web/help/index.html（顶栏"? 帮助"新页面打开），
    # 文档真相源=docs/MergePlayer用户使用文档.md；其「相关文档」引用的
    # display-standalone-api.md / display-deployment.md 也已收进同目录。
    # 每次构建把三份文档覆盖到部署副本，避免帮助页与 docs 漂移
    # （help/*.md 是源码态预览快照，不作为权威副本；help/index.html|css|js 随目录复制）。
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:MergePlayer>/web/help"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/MergePlayer用户使用文档.md"
        "$<TARGET_FILE_DIR:MergePlayer>/web/help/guide.md"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/display-standalone-api.md"
        "$<TARGET_FILE_DIR:MergePlayer>/web/help/display-standalone-api.md"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/display-deployment.md"
        "$<TARGET_FILE_DIR:MergePlayer>/web/help/display-deployment.md"
    # 文档截图等资源（docs/img.png 等）随构建同步到 help/
    ${HELP_IMAGE_COPY_CMDS}
    COMMENT "deploy standalone web -> bin/display/web/ (help doc + images synced)"
    VERBATIM)
