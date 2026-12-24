# -*- coding: utf-8 -*-
"""把 flow_en.ts 的词条结构同步到快照语言 .ts（ja/zh_TW/fr）。

- flow_en.ts 是 lupdate 唯一维护对象；快照语言按 (context, source) 对齐
- 新增词条：插入译文（zh_TW=s2twp 转换；ja/fr 查可选映射表，缺则空译回退中文）
- flow_en 已删词条：从快照同步删除
- 用法：python Temp/sync_multilang.py [lang ...]  默认 ja zh_TW fr
"""
import sys, json, xml.etree.ElementTree as ET
from opencc import OpenCC

CC = OpenCC('s2twp')
# 可选手工映射：(lang, ctx, src) -> 译文
EXTRA = {
    ('en', '*', '*'): {},
    ('ja', 'SettingWidget', '简体中文'): '簡体字中国語',
    ('ja', 'SettingWidget', '繁体中文'): '繁体字中国語',
    ('fr', 'SettingWidget', '简体中文'): 'Chinois (simplifié)',
    ('fr', 'SettingWidget', '繁体中文'): 'Chinois (traditionnel)',
    ('ja', 'SettingWidget', '浅色'): 'ライト',
    ('ja', 'SettingWidget', '深色'): 'ダーク',
    ('ja', 'SettingWidget', '界面主题，切换后重启生效'): 'テーマは再起動後に反映されます',
    ('fr', 'SettingWidget', '浅色'): 'Clair',
    ('fr', 'SettingWidget', '深色'): 'Sombre',
    ('fr', 'SettingWidget', '界面主题，切换后重启生效'): "Thème de l'interface, appliqué après redémarrage",
    # ---- 抠像/效果区（2026-12-07 简化模型终态 UI 词条）----
    ('ja', '*', '%1'): '%1',
    ('fr', '*', '%1'): '%1',
    # ---- 添加片段菜单三级目录（2026-12-07 分类词条）----
    ('ja', 'Plugin', '媒体'): 'メディア',
    ('ja', 'Plugin', '控制'): 'コントロール',
    ('ja', 'BaseTimelineView', '其他'): 'その他',
    ('fr', 'Plugin', '媒体'): 'Médias',
    ('fr', 'Plugin', '控制'): 'Contrôle',
    ('fr', 'BaseTimelineView', '其他'): 'Autres',
    # ---- 分类细化回退（2026-12-08 用户拍板保留原两分类：媒体/控制）----
    # ---- 标记点菜单（2026-12-07/08）----
    ('ja', 'BaseTimelineView', '在此添加标记'): 'ここにマーカーを追加',
    ('ja', 'BaseTimelineView', '跳转到标记 %1'): 'マーカー %1 へ移動',
    ('ja', 'BaseTimelineView', '删除标记 %1'): 'マーカー %1 を削除',
    ('fr', 'BaseTimelineView', '在此添加标记'): 'Ajouter un repère ici',
    ('fr', 'BaseTimelineView', '跳转到标记 %1'): 'Aller au repère %1',
    ('fr', 'BaseTimelineView', '删除标记 %1'): 'Supprimer le repère %1',
    ('ja', 'ms::QtTimelineModelAdapter', '效果'): 'エフェクト',
    ('ja', 'ms::TweenSection', '关'): 'オフ',
    ('ja', 'ms::TweenSection', '选色'): '選色',
    ('ja', 'ms::TweenSection', '反选'): '反転',
    ('ja', 'ms::TweenSection', '抠像'): 'キーイング',
    ('ja', 'ms::TweenSection', '选择抠像目标色'): 'キーイングのターゲット色を選択',
    ('ja', 'ms::TweenSection', '合成（不透明度 / 颜色 / 抠像 / 音频增益）'):
        '合成（不透明度 / カラー / キーイング / 音声ゲイン）',
    ('ja', 'ms::TweenSection', '不透明度 [0,1]（与素材自身 alpha 相乘）；RGB 增益 [0,2]（R/G/B 线性增益，1.0=不变）；Gamma [0.1,4]（1.0=不校正，pow(c,1/γ)）；抠像（目标色→alpha，可选反选）；音频增益 [0,2]（线性，1.0=不衰减，0=静音）——点击标题展开'):
        '不透明度 [0,1]（素材自身のアルファと乗算）；RGBゲイン [0,2]（R/G/B 線形ゲイン、1.0=変更なし）；ガンマ [0.1,4]（1.0=補正なし、pow(c,1/γ)）；キーイング（ターゲット色→アルファ、反転対応）；音声ゲイン [0,2]（線形、1.0=減衰なし、0=ミュート）——タイトルをクリックで展開',
    ('ja', 'ms::TweenSection', '抠像：与目标色距离 ≤ 容差的像素变透明（容差边缘自动羽化）；\n反选：保留目标色近邻、抠除其余——如目标色取黑色后选反选 = 抠除黑色以外的全部颜色'):
        'キーイング：ターゲット色との距離が許容差以下のピクセルを透明化（縁は自動フェザー）；\n反転：ターゲット色に近い色を残し、それ以外を削除——例：黒をターゲットにして反転を選ぶと黒以外をすべて削除',
    ('ja', 'ms::TweenSection', '恢复默认抠像（关 + 纯绿目标 + 容差 0.5）——静态属性无动画通道，直接写回静态基准'):
        'キーイングをデフォルトに戻す（オフ + 純緑ターゲット + 許容差 0.5）——静的属性にアニメーションチャンネルはなく、静的基準に直接書き戻します',
    ('ja', 'ms::TweenSection', '目标色：点色块打开取色器（色轮/HSV/Hex/屏幕拾色）——建议拾取背景大面积纯色而非边缘（边缘混色会扩大羽化带）'):
        'ターゲット色：スウォッチをクリックでカラーピッカーを開く（カラーホイール/HSV/Hex/画面スポイト）——縁ではなく背景の広い平坦な領域を拾うことを推奨（縁の混色はフェザー帯を広げます）',
    ('ja', 'ms::TweenSection', '容差：与目标色的距离 ≤ 容差的像素变透明（默认 0.5）——调大 = 抠除范围扩大；容差边缘 15% 自动羽化，边缘平滑过渡'):
        '許容差：ターゲット色との距離が許容差以下のピクセルが透明になります（既定 0.5）——大きくすると削除範囲が広がります；許容差の外側 15% は自動フェザーで滑らかな縁になります',
    ('fr', 'ms::QtTimelineModelAdapter', '效果'): 'Effets',
    ('fr', 'ms::TweenSection', '关'): 'Désactivé',
    ('fr', 'ms::TweenSection', '选色'): 'Couleur clé',
    ('fr', 'ms::TweenSection', '反选'): 'Inversé',
    ('fr', 'ms::TweenSection', '抠像'): 'Incrustation',
    ('fr', 'ms::TweenSection', '选择抠像目标色'): 'Choisir la couleur cible de l\u2019incrustation',
    ('fr', 'ms::TweenSection', '合成（不透明度 / 颜色 / 抠像 / 音频增益）'):
        'Composition (Opacité / Couleur / Incrustation / Gain audio)',
    ('fr', 'ms::TweenSection', '不透明度 [0,1]（与素材自身 alpha 相乘）；RGB 增益 [0,2]（R/G/B 线性增益，1.0=不变）；Gamma [0.1,4]（1.0=不校正，pow(c,1/γ)）；抠像（目标色→alpha，可选反选）；音频增益 [0,2]（线性，1.0=不衰减，0=静音）——点击标题展开'):
        'Opacité [0,1] (multipliée avec l\u2019alpha du média) ; gain RVB [0,2] (gain linéaire par canal, 1,0 = inchangé) ; gamma [0,1,4] (1,0 = aucune correction, pow(c,1/γ)) ; incrustation (couleur cible → alpha, inversion possible) ; gain audio [0,2] (linéaire, 1,0 = inchangé, 0 = muet) — cliquer le titre pour déplier',
    ('fr', 'ms::TweenSection', '抠像：与目标色距离 ≤ 容差的像素变透明（容差边缘自动羽化）；\n反选：保留目标色近邻、抠除其余——如目标色取黑色后选反选 = 抠除黑色以外的全部颜色'):
        'Incrustation : les pixels à une distance ≤ la tolérance de la couleur cible deviennent transparents (bords adoucis automatiquement) ;\nInversé : conserver les couleurs proches de la cible et supprimer le reste — p. ex. choisir le noir puis Inversé pour tout supprimer sauf le noir',
    ('fr', 'ms::TweenSection', '恢复默认抠像（关 + 纯绿目标 + 容差 0.5）——静态属性无动画通道，直接写回静态基准'):
        'Réinitialiser l\u2019incrustation (Désactivé + cible vert pur + tolérance 0,5) — les propriétés statiques n\u2019ont pas de canal d\u2019animation ; réécrit directement la base statique',
    ('fr', 'ms::TweenSection', '目标色：点色块打开取色器（色轮/HSV/Hex/屏幕拾色）——建议拾取背景大面积纯色而非边缘（边缘混色会扩大羽化带）'):
        'Couleur cible : cliquer la pastille pour ouvrir le sélecteur (roue/TSV/Hex/pipette écran) — choisir une grande zone plate du fond plutôt qu\u2019un bord (les mélanges de bord élargissent la bande de fondu)',
    ('fr', 'ms::TweenSection', '容差：与目标色的距离 ≤ 容差的像素变透明（默认 0.5）——调大 = 抠除范围扩大；容差边缘 15% 自动羽化，边缘平滑过渡'):
        'Tolérance : les pixels à une distance ≤ la tolérance de la couleur cible deviennent transparents (défaut 0,5) — plus grand = suppression plus large ; les 15 % extérieurs de la tolérance sont adoucis automatiquement pour des bords lisses',

    # ---- SpatialPannerNode / SpeakerLayoutViewport（2026-12-21）----
    ('ja', 'Nodes::SpatialPannerDialog', '+ 扬声器'): '＋ スピーカー',
    ('fr', 'Nodes::SpatialPannerDialog', '+ 扬声器'): '+ Haut-parleur',
    ('ja', 'Nodes::SpatialPannerDialog', '- 删除选中'): '－ 選択を削除',
    ('fr', 'Nodes::SpatialPannerDialog', '- 删除选中'): '- Supprimer la sélection',
    ('ja', 'Nodes::SpatialPannerDialog', '适应视图'): '表示を合わせる',
    ('fr', 'Nodes::SpatialPannerDialog', '适应视图'): 'Ajuster la vue',
    ('ja', 'Nodes::SpatialPannerDialog', '预设: 环绕8'): 'プリセット: サラウンド8',
    ('fr', 'Nodes::SpatialPannerDialog', '预设: 环绕8'): 'Préréglage : Surround 8',
    ('ja', 'Nodes::SpatialPannerDialog', '预设: 5.1'): 'プリセット: 5.1',
    ('fr', 'Nodes::SpatialPannerDialog', '预设: 5.1'): 'Préréglage : 5.1',
    ('ja', 'Nodes::SpatialPannerDialog', '预设: 7.1.4'): 'プリセット: 7.1.4',
    ('fr', 'Nodes::SpatialPannerDialog', '预设: 7.1.4'): 'Préréglage : 7.1.4',
    ('ja', 'Nodes::SpatialPannerDialog', '显示声源射线'): '音源レイを表示',
    ('fr', 'Nodes::SpatialPannerDialog', '显示声源射线'): 'Afficher les rayons de la source',
    ('ja', 'Nodes::SpatialPannerDialog', '选中扬声器坐标 (m)'): '選択したスピーカーの座標 (m)',
    ('fr', 'Nodes::SpatialPannerDialog', '选中扬声器坐标 (m)'): 'Position du haut-parleur sélectionné (m)',
    ('ja', 'Nodes::SpatialPannerDialog', '声源位置测试 (m)'): '音源位置テスト (m)',
    ('fr', 'Nodes::SpatialPannerDialog', '声源位置测试 (m)'): 'Test de position de la source (m)',
    ('ja', 'Nodes::SpatialPannerDialog', 'DBAP 参数'): 'DBAP パラメータ',
    ('fr', 'Nodes::SpatialPannerDialog', 'DBAP 参数'): 'Paramètres DBAP',
    ('ja', 'Nodes::SpatialPannerDialog', '空间音频布局编辑 - Spatial Panner'): '空间オーディオ配置エディタ - Spatial Panner',
    ('fr', 'Nodes::SpatialPannerDialog', '空间音频布局编辑 - Spatial Panner'): 'Éditeur de disposition audio spatiale - Spatial Panner',
    ('ja', 'Nodes::SpatialPannerDialog', '扬声器 %1 只 | 拖动视口中的扬声器调整位置，双击地面新增，Delete 删除'):
        'スピーカー %1 台 | ビュー内でドラッグして移動、地面をダブルクリックで追加、Delete で削除',
    ('fr', 'Nodes::SpatialPannerDialog', '扬声器 %1 只 | 拖动视口中的扬声器调整位置，双击地面新增，Delete 删除'):
        '%1 haut-parleurs | Glisser dans la vue pour déplacer, double-clic sur le sol pour ajouter, Suppr pour retirer',
    ('ja', 'Nodes::SpatialPannerDialog', '扬声器 %1 只 | 增益 Σg²=1（等功率）'): 'スピーカー %1 台 | ゲイン Σg²=1（等電力）',
    ('fr', 'Nodes::SpatialPannerDialog', '扬声器 %1 只 | 增益 Σg²=1（等功率）'): '%1 haut-parleurs | Gain Σg²=1 (puissance égale)',
    ('ja', 'Nodes::SpatialPannerPanel', '布局编辑'): '配置編集',
    ('fr', 'Nodes::SpatialPannerPanel', '布局编辑'): 'Modifier la disposition',
    ('ja', 'Nodes::SpatialPannerPanel', '打开扬声器布局编辑窗口'): 'スピーカー配置編集ウィンドウを開く',
    ('fr', 'Nodes::SpatialPannerPanel', '打开扬声器布局编辑窗口'): 'Ouvrir la fenêtre d’édition de la disposition des haut-parleurs',
    ('ja', 'Nodes::SpeakerLayoutViewport', '左键拖动扬声器，按住 X/Y/Z 锁定轴向；双击地面添加扬声器；右键旋转，中键或 Shift+左键平移，滚轮缩放；Delete 删除选中'):
        '左ドラッグでスピーカー移動、X/Y/Z 押下で軸固定、地面ダブルクリックで追加、右ドラッグで回転、中ドラッグまたは Shift＋左ドラッグで平行移動、ホイールでズーム、Delete で削除',
    ('fr', 'Nodes::SpeakerLayoutViewport', '左键拖动扬声器，按住 X/Y/Z 锁定轴向；双击地面添加扬声器；右键旋转，中键或 Shift+左键平移，滚轮缩放；Delete 删除选中'):
        'Glisser à gauche pour déplacer, maintenir X/Y/Z pour verrouiller un axe, double-clic sur le sol pour ajouter, clic droit pour pivoter, molette du milieu ou Maj+clic gauche pour translater, molette pour zoomer, Suppr pour supprimer',
    ('ja', 'Nodes::SpeakerLayoutViewport', '在地面添加扬声器'): '地面にスピーカーを追加',
    ('fr', 'Nodes::SpeakerLayoutViewport', '在地面添加扬声器'): 'Ajouter un haut-parleur au sol',
    ('ja', 'Nodes::SpeakerLayoutViewport', '删除选中扬声器'): '選択したスピーカーを削除',
    ('fr', 'Nodes::SpeakerLayoutViewport', '删除选中扬声器'): 'Supprimer le haut-parleur sélectionné',
    ('ja', 'Nodes::SpeakerLayoutViewport', '适应视图'): '表示を合わせる',
    ('fr', 'Nodes::SpeakerLayoutViewport', '适应视图'): 'Ajuster la vue',
    ('ja', 'ms::QtTimelineModelAdapter', 'SMPTE 彩条（默认）'): 'SMPTE カラーバー（デフォルト）',
    ('fr', 'ms::QtTimelineModelAdapter', 'SMPTE 彩条（默认）'): 'Barres SMPTE (défaut)',

    # ---- 批量审查补齐：曲线/跳转/等待/DAW/标记等（2026-12-24）----
    ('ja', 'Plugin', '曲线 1D'): '1D カーブ',
    ('fr', 'Plugin', '曲线 1D'): 'Courbe 1D',
    ('ja', 'Plugin', '曲线 2D'): '2D カーブ',
    ('fr', 'Plugin', '曲线 2D'): 'Courbe 2D',
    ('ja', 'Plugin', '曲线'): 'カーブ',
    ('fr', 'Plugin', '曲线'): 'Courbe',
    ('ja', 'Plugin', '跳转'): 'ジャンプ',
    ('fr', 'Plugin', '跳转'): 'Saut',
    ('ja', 'Plugin', '（曲线片段无需媒体文件）'): '（カーブクリップにメディアファイルは不要）',
    ('fr', 'Plugin', '（曲线片段无需媒体文件）'): '(Les clips de courbe ne nécessitent aucun fichier média)',
    ('ja', 'Plugin', '（跳转片段无需媒体文件）'): '（ジャンプクリップにメディアファイルは不要）',
    ('fr', 'Plugin', '（跳转片段无需媒体文件）'): '(Les clips de saut ne nécessitent aucun fichier média)',
    ('ja', 'Plugin', '（等待片段无需媒体文件）'): '（ウェイトクリップにメディアファイルは不要）',
    ('fr', 'Plugin', '（等待片段无需媒体文件）'): '(Les clips d\u2019attente ne nécessitent aucun fichier média)',
    ('ja', 'Plugin', 'Art-Net 时间码解码（ArtTimeCode）'): 'Art-Net タイムコード デコード（ArtTimeCode）',
    ('fr', 'Plugin', 'Art-Net 时间码解码（ArtTimeCode）'): 'Décodage du timecode Art-Net (ArtTimeCode)',
    ('ja', 'Plugin', 'Art-Net 时间码生成（ArtTimeCode）'): 'Art-Net タイムコード 生成（ArtTimeCode）',
    ('fr', 'Plugin', 'Art-Net 时间码生成（ArtTimeCode）'): 'Génération du timecode Art-Net (ArtTimeCode)',
    # ---- 停止并归零回起点（曲线/解码器接口同文 9 context 一网打尽）----
    ('ja', '*', '停止并归零回起点'): '停止して先頭に戻る',
    ('fr', '*', '停止并归零回起点'): 'Arrêter et revenir au début',
    # ---- Jump ----
    ('ja', 'ms::JumpClipSection', '跳转'): 'ジャンプ',
    ('fr', 'ms::JumpClipSection', '跳转'): 'Saut',
    ('ja', 'ms::JumpClipSection', '跳转目标'): 'ジャンプ先',
    ('fr', 'ms::JumpClipSection', '跳转目标'): 'Cible du saut',
    ('ja', 'ms::JumpClipSection', '目标时刻'): '目標時刻',
    ('fr', 'ms::JumpClipSection', '目标时刻'): 'Instant cible',
    ('ja', 'ms::JumpClipSection', '由所选标记决定（只读显示）'): '選択したマーカーで決定（読み取り専用）',
    ('fr', 'ms::JumpClipSection', '由所选标记决定（只读显示）'): 'Déterminé par le repère sélectionné (lecture seule)',
    ('ja', 'ms::JumpClipSection', '播放头到达本点不停留，直接跳转到所选标记/起点（标尺右键可打标记；可做循环/跳段结构）'):
        '再生ヘッドはここで停止せず、選択したマーカー/先頭へ即座にジャンプします（ルーラー右クリックでマーカー追加。ループ/スキップ構造に利用）',
    ('fr', 'ms::JumpClipSection', '播放头到达本点不停留，直接跳转到所选标记/起点（标尺右键可打标记；可做循环/跳段结构）'):
        'La tête de lecture ne s\u2019arrête pas ici : elle saute directement au repère/début sélectionné (clic droit sur la règle pour ajouter des repères ; utile pour les boucles/sauts)',
    # ---- Wait ----
    ('ja', 'ms::WaitClipSection', '播放头到达本点暂停，按空格 / 播放键继续播放（等待即暂停，无独立放行键）'):
        '再生ヘッドはここで一時停止します。スペース / 再生キーで続行します（ウェイト＝一時停止、独立した継続キーはありません）',
    ('fr', 'ms::WaitClipSection', '播放头到达本点暂停，按空格 / 播放键继续播放（等待即暂停，无独立放行键）'):
        'La tête de lecture se met en pause ici ; appuyer sur Espace / Lecture pour continuer (attendre = mettre en pause ; aucune touche de reprise distincte)',
    # ---- Curve1D/2D/3D Section（结构副本三连）----
    ('ja', 'ms::Curve1DClipSection', '一维曲线（y = f(progress)）'): '1D カーブ（y = f(progress)）',
    ('fr', 'ms::Curve1DClipSection', '一维曲线（y = f(progress)）'): 'Courbe 1D (y = f(progress))',
    ('ja', 'ms::Curve2DClipSection', '二维曲线（XY 平面）'): '2D カーブ（XY 平面）',
    ('fr', 'ms::Curve2DClipSection', '二维曲线（XY 平面）'): 'Courbe 2D (plan XY)',
    ('ja', 'ms::Curve1DClipSection', '输出消息'): '出力メッセージ',
    ('ja', 'ms::Curve2DClipSection', '输出消息'): '出力メッセージ',
    ('ja', 'ms::CurveClipSection', '输出消息'): '出力メッセージ',
    ('fr', 'ms::Curve1DClipSection', '输出消息'): 'Messages de sortie',
    ('fr', 'ms::Curve2DClipSection', '输出消息'): 'Messages de sortie',
    ('fr', 'ms::CurveClipSection', '输出消息'): 'Messages de sortie',
    ('ja', 'ms::Curve1DClipSection', '播放期间按包络取值逐帧发送'):
        '再生中はエンベロープ値を毎フレーム送信',
    ('fr', 'ms::Curve1DClipSection', '播放期间按包络取值逐帧发送'):
        'Pendant la lecture, envoyer la valeur d\u2019enveloppe à chaque image',
    ('ja', 'ms::Curve2DClipSection', '播放期间按曲线位置逐帧发送'):
        '再生中はカーブ位置を毎フレーム送信',
    ('fr', 'ms::Curve2DClipSection', '播放期间按曲线位置逐帧发送'):
        'Pendant la lecture, envoyer la position de la courbe à chaque image',
    ('ja', 'ms::CurveClipSection', '播放期间按曲线位置逐帧发送'):
        '再生中はカーブ位置を毎フレーム送信',
    ('ja', 'ms::Curve1DClipSection', '按包络中点（50% 进度）求值一次并全部发送（与播放触发同一入口）\n表达式可用 $value（曲线输出值）、$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式留空 = 发送单值列表 [value]'):
        'エンベロープ中点（進捗 50%）で一度評価してすべて送信（再生トリガーと同じ入口）\n式では $value（カーブ出力値）、$percent（クリップ内進捗 0~1）、$frame（クリップ内相対フレーム番号）が使用可能；空欄 = 単一値リスト [value] を送信',
    ('fr', 'ms::Curve1DClipSection', '按包络中点（50% 进度）求值一次并全部发送（与播放触发同一入口）\n表达式可用 $value（曲线输出值）、$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式留空 = 发送单值列表 [value]'):
        'Évaluer une fois au milieu de l\u2019enveloppe (50 % de progression) et tout envoyer (même entrée que le déclencheur de lecture)\nExpressions : $value (sortie de la courbe), $percent (progression dans le clip 0~1), $frame (index d\u2019image dans le clip) ; vide = envoyer une liste à une seule valeur [value]',
    ('ja', 'ms::Curve2DClipSection', '按曲线中点（50% 进度）求值一次并全部发送（与播放触发同一入口）\n表达式可用 $x/$y（曲线坐标）、$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式留空 = 发送列表 [x,y]'):
        'カーブ中点（進捗 50%）で一度評価してすべて送信（再生トリガーと同じ入口）\n式では $x/$y（カーブ座標）、$percent（クリップ内進捗 0~1）、$frame（クリップ内相対フレーム番号）が使用可能；空欄 = リスト [x,y] を送信',
    ('fr', 'ms::Curve2DClipSection', '按曲线中点（50% 进度）求值一次并全部发送（与播放触发同一入口）\n表达式可用 $x/$y（曲线坐标）、$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式留空 = 发送列表 [x,y]'):
        'Évaluer une fois au milieu de la courbe (50 % de progression) et tout envoyer (même entrée que le déclencheur de lecture)\nExpressions : $x/$y (coordonnées de courbe), $percent (progression dans le clip 0~1), $frame (index d\u2019image dans le clip) ; vide = envoyer la liste [x,y]',
    ('ja', 'ms::CurveClipSection', '按曲线中点（50% 进度）求值一次并全部发送（与播放触发同一入口）\n表达式可用 $x/$y/$z（曲线坐标）、$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式留空 = 发送列表 [x,y,z]'):
        'カーブ中点（進捗 50%）で一度評価してすべて送信（再生トリガーと同じ入口）\n式では $x/$y/$z（カーブ座標）、$percent（クリップ内進捗 0~1）、$frame（クリップ内相対フレーム番号）が使用可能；空欄 = リスト [x,y,z] を送信',
    ('fr', 'ms::CurveClipSection', '按曲线中点（50% 进度）求值一次并全部发送（与播放触发同一入口）\n表达式可用 $x/$y/$z（曲线坐标）、$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式留空 = 发送列表 [x,y,z]'):
        'Évaluer une fois au milieu de la courbe (50 % de progression) et tout envoyer (même entrée que le déclencheur de lecture)\nExpressions : $x/$y/$z (coordonnées de la courbe), $percent (progression dans le clip 0~1), $frame (index d\u2019image dans le clip) ; vide = envoyer la liste [x,y,z]',
    # ---- DAW 点播控制器节点 ----
    ('ja', 'Nodes::DAWControllerDataModel', '已加载 %1 个播放器 / %2 个通道'): 'プレーヤー %1 台 / チャンネル %2 を読み込みました',
    ('fr', 'Nodes::DAWControllerDataModel', '已加载 %1 个播放器 / %2 个通道'): '%1 lecteurs / %2 canaux chargés',
    ('ja', 'Nodes::DAWControllerDataModel', '指令发送失败: %1 (%2)'): 'コマンド送信失敗: %1 (%2)',
    ('fr', 'Nodes::DAWControllerDataModel', '指令发送失败: %1 (%2)'): 'Échec d\u2019envoi de la commande : %1 (%2)',
    ('ja', 'Nodes::DAWControllerDataModel', '指令被拒绝: %1 (HTTP %2 %3)'): 'コマンドが拒否されました: %1 (HTTP %2 %3)',
    ('fr', 'Nodes::DAWControllerDataModel', '指令被拒绝: %1 (HTTP %2 %3)'): 'Commande rejetée : %1 (HTTP %2 %3)',
    ('ja', 'Nodes::DAWControllerDataModel', 'stop_all（全部播放器）'): 'stop_all（全プレーヤー）',
    ('fr', 'Nodes::DAWControllerDataModel', 'stop_all（全部播放器）'): 'stop_all (tous les lecteurs)',
    ('ja', 'Nodes::DAWControllerDataModel', '已发送: %1 ...'): '送信済み: %1 ...',
    ('fr', 'Nodes::DAWControllerDataModel', '已发送: %1 ...'): 'Envoyé : %1 ...',
    ('ja', 'Nodes::DAWControllerDataModel', '\n[点播按钮]'): '\n[オンデマンドボタン]',
    ('fr', 'Nodes::DAWControllerDataModel', '\n[点播按钮]'): '\n[Boutons à la demande]',
    ('ja', 'Nodes::DAWControllerDataModel', '  ▶播放中'): '  ▶再生中',
    ('fr', 'Nodes::DAWControllerDataModel', '  ▶播放中'): '  \u25b6 En lecture',
    ('ja', 'Nodes::DAWControllerDataModel', '\n状态: 播放中'): '\n状態: 再生中',
    ('fr', 'Nodes::DAWControllerDataModel', '\n状态: 播放中'): '\nÉtat : lecture',
    ('ja', 'Nodes::DAWControllerDataModel', '\n状态: 已停止'): '\n状態: 停止',
    ('fr', 'Nodes::DAWControllerDataModel', '\n状态: 已停止'): '\nÉtat : arrêté',
    ('ja', 'Nodes::DAWControllerInterface', 'GET /api/daily/playlist 获取当天播放列表'): 'GET /api/daily/playlist 本日のプレイリストを取得',
    ('fr', 'Nodes::DAWControllerInterface', 'GET /api/daily/playlist 获取当天播放列表'): 'GET /api/daily/playlist — récupérer la playlist du jour',
    ('ja', 'Nodes::DAWControllerInterface', 'POST /api/player/control {"operate":"stop_all"}\n停止当天全部播放器'):
        'POST /api/player/control {"operate":"stop_all"}\n本日の全プレーヤーを停止',
    ('fr', 'Nodes::DAWControllerInterface', 'POST /api/player/control {"operate":"stop_all"}\n停止当天全部播放器'):
        'POST /api/player/control {"operate":"stop_all"}\nArrêter tous les lecteurs du jour',
    ('ja', 'Nodes::DAWControllerInterface', '播放器列表 (每行一个控制通道, 点击图标播放/停止):'):
        'プレーヤー一覧（1 行 = 1 制御チャンネル、アイコンをクリックで再生/停止）:',
    ('fr', 'Nodes::DAWControllerInterface', '播放器列表 (每行一个控制通道, 点击图标播放/停止):'):
        'Liste des lecteurs (un canal de contrôle par ligne ; cliquer l\u2019icône pour lecture/arrêt) :',
    # ---- 授权 SDK / QtNodes ----
    ('ja', 'LicenseClientSdk', '未找到 SDK 原生库 licensingclient.dll（需与 MergeLink.exe 同目录，或用环境变量 LICENSE_SDK_LIB 指定完整路径）。授权功能不可用。'):
        'SDK ネイティブライブラリ licensingclient.dll が見つかりません（MergeLink.exe と同じフォルダに置くか、環境変数 LICENSE_SDK_LIB に完全パスを指定してください）。ライセンス機能は利用できません。',
    ('fr', 'LicenseClientSdk', '未找到 SDK 原生库 licensingclient.dll（需与 MergeLink.exe 同目录，或用环境变量 LICENSE_SDK_LIB 指定完整路径）。授权功能不可用。'):
        'Bibliothèque native du SDK licensingclient.dll introuvable (elle doit être à côté de MergeLink.exe, ou définir LICENSE_SDK_LIB avec son chemin complet). Les fonctions de licence sont indisponibles.',
    ('ja', 'QtNodes::DataFlowGraphicsScene', '无法解析场景文件：文件损坏或格式不正确。'):
        'シーンファイルを解析できません：ファイルが破損しているか形式が不正です。',
    ('fr', 'QtNodes::DataFlowGraphicsScene', '无法解析场景文件：文件损坏或格式不正确。'):
        'Impossible d\u2019analyser le fichier de scène : corrompu ou format invalide.',
    ('ja', 'Curve1DEditor', '左键拖动控制点（横轴=进度，限制在相邻点之间）；单击曲线切换编辑目标；双击插入点；中键或右键上下平移，滚轮缩放（仅 Y 轴）；Delete 删除选中点。横轴显示完整进度范围'):
        '左ドラッグで制御点を移動（横軸=進捗、隣接点間に制限）；カーブをクリックで編集対象を切替；ダブルクリックで点を挿入；中/右ドラッグで上下移動、ホイールでズーム（Y 軸のみ）；Delete で選択点を削除。横軸は進捗の全範囲を表示',
    ('fr', 'Curve1DEditor', '左键拖动控制点（横轴=进度，限制在相邻点之间）；单击曲线切换编辑目标；双击插入点；中键或右键上下平移，滚轮缩放（仅 Y 轴）；Delete 删除选中点。横轴显示完整进度范围'):
        'Glisser à gauche pour déplacer les points de contrôle (axe X = progression, borné entre points voisins) ; cliquer la courbe pour changer de cible ; double-clic pour insérer un point ; molette du milieu ou clic droit pour déplacer, molette pour zoomer (axe Y uniquement) ; Suppr supprime le point sélectionné. L\u2019axe X affiche la plage complète de progression',

    # ---- TestPattern 测试图调试片段（2026-12-24）----
    ('ja', 'Plugin', '测试图'): 'テストパターン',
    ('fr', 'Plugin', '测试图'): 'Mire d\u2019essai',
    ('ja', 'Plugin', '调试'): 'デバッグ',
    ('fr', 'Plugin', '调试'): 'Débogage',
    ('ja', 'ms::TestPatternClipSection', 'SMPTE 彩条'): 'SMPTE カラーバー',
    ('fr', 'ms::TestPatternClipSection', 'SMPTE 彩条'): 'Barres SMPTE',
    ('ja', 'ms::TestPatternClipSection', '灰阶条'): 'グレースケール',
    ('fr', 'ms::TestPatternClipSection', '灰阶条'): 'Nuancier de gris',
    ('ja', 'ms::TestPatternClipSection', '网格准星'): 'グリッド十字',
    ('fr', 'ms::TestPatternClipSection', '网格准星'): 'Grille & réticule',
    ('ja', 'ms::TestPatternClipSection', '棋盘格'): 'チェッカーボード',
    ('fr', 'ms::TestPatternClipSection', '棋盘格'): 'Damier',
    ('ja', 'ms::TestPatternClipSection', '滚动条纹'): 'スクロール縞',
    ('fr', 'ms::TestPatternClipSection', '滚动条纹'): 'Barres défilantes',
    ('ja', 'ms::TestPatternClipSection', '帧计数'): 'フレームカウンター',
    ('fr', 'ms::TestPatternClipSection', '帧计数'): 'Compteur d\u2019images',
    ('ja', 'ms::TestPatternClipSection', '彩色纹理'): 'カラーテクスチャ',
    ('fr', 'ms::TestPatternClipSection', '彩色纹理'): 'Texture couleur',
    ('ja', 'ms::TestPatternClipSection', '测试图'): 'テストパターン',
    ('fr', 'ms::TestPatternClipSection', '测试图'): 'Mire d\u2019essai',
    ('ja', 'ms::TestPatternClipSection', '图案'): 'パターン',
    ('fr', 'ms::TestPatternClipSection', '图案'): 'Motif',
    ('ja', 'ms::TestPatternClipSection', '内置测试图案：SMPTE 彩条（色彩校准）/ 灰阶（亮度层次）/ 网格准星（对位与几何畸变）/ 棋盘（对齐参照）/ 滚动条纹（延迟测量）/帧计数（25fps 循环 0..24，端到端延迟帧数直读）/ 彩色纹理（多屏色彩一致性）。'):
        '内蔵テストパターン：SMPTE カラーバー（色調整）/ グレースケール（階調）/ グリッド十字（位置合わせと幾何歪み）/ チェッカー（整列基準）/ スクロール縞（遅延測定）/ フレームカウンター（25fps で 0..24 ループ、端末間遅延をフレーム数で直読）/ カラーテクスチャ（マルチスクリーンの色一貫性）。',
    ('fr', 'ms::TestPatternClipSection', '内置测试图案：SMPTE 彩条（色彩校准）/ 灰阶（亮度层次）/ 网格准星（对位与几何畸变）/ 棋盘（对齐参照）/ 滚动条纹（延迟测量）/帧计数（25fps 循环 0..24，端到端延迟帧数直读）/ 彩色纹理（多屏色彩一致性）。'):
        'Motifs de test intégrés : barres SMPTE (étalonnage couleur) / nuancier (niveaux) / grille & réticule (alignement et géométrie) / damier (référence d\u2019alignement) / barres défilantes (mesure de latence) / compteur d\u2019images (boucle 25 i/s 0..24, latence de bout en bout en images) / texture couleur (cohérence des couleurs multi-écrans).',
    ('ja', 'ms::QtTimelineModelAdapter', 'SMPTE 彩条（默认）'): 'SMPTE カラーバー（デフォルト）',
    ('fr', 'ms::QtTimelineModelAdapter', 'SMPTE 彩条（默认）'): 'Barres SMPTE (défaut)',

    # ---- 历史洞批量清零（2026-12-24 全量审查：曲线接口/授权页/设置页/触发器）----
    ('ja', 'Curve1DPanel', '播放'): '再生',
    ('fr', 'Curve1DPanel', '播放'): 'Lecture',
    ('ja', 'Curve1DPanel', '暂停'): '一時停止',
    ('fr', 'Curve1DPanel', '暂停'): 'Pause',
    ('ja', '*', '播放'): '再生',
    ('fr', '*', '播放'): 'Lecture',
    ('ja', '*', '暂停'): '一時停止',
    ('fr', '*', '暂停'): 'Pause',
    ('ja', '*', '停止'): '停止',
    ('fr', '*', '停止'): 'Arrêt',
    ('ja', 'LicenseClientSdk', '已取消或授权未通过'): 'キャンセルされたか、ライセンス認証に失敗しました',
    ('fr', 'LicenseClientSdk', '已取消或授权未通过'): 'Annulé ou validation de licence échouée',
    ('ja', 'LicenseClientSdk', '打开授权页失败'): 'ライセンスページを開けませんでした',
    ('fr', 'LicenseClientSdk', '打开授权页失败'): 'Échec de l\u2019ouverture de la page de licence',
    ('ja', 'LicenseClientSdk', '授权页还开着'): 'ライセンスページがまだ開いています',
    ('fr', 'LicenseClientSdk', '授权页还开着'): 'La page de licence est encore ouverte',
    ('ja', 'LicenseClientSdk', '没有打开的授权页'): '開いているライセンスページがありません',
    ('fr', 'LicenseClientSdk', '没有打开的授权页'): 'Aucune page de licence ouverte',
    ('ja', 'LicenseClientSdk', '结果缓冲区不足（至少 1024 字节）'): '結果バッファが不足しています（最低 1024 バイト）',
    ('fr', 'LicenseClientSdk', '结果缓冲区不足（至少 1024 字节）'): 'Tampon de résultat insuffisant (au moins 1024 octets)',
    ('ja', 'LicenseManager', '未完成授权或授权校验未通过'): 'ライセンスが未完了または検証に失敗しました',
    ('fr', 'LicenseManager', '未完成授权或授权校验未通过'): 'Licence incomplète ou validation échouée',
    ('ja', 'MenuBarWidget', '未找到系统信息工具： %1 请确认部署目录包含 SysInfoViewer.exe。'):
        'システム情報ツールが見つかりません： %1 デプロイフォルダに SysInfoViewer.exe が含まれているか確認してください。',
    ('fr', 'MenuBarWidget', '未找到系统信息工具： %1 请确认部署目录包含 SysInfoViewer.exe。'):
        'Outil d\u2019infos système introuvable : %1 vérifier que le dossier de déploiement contient SysInfoViewer.exe.',
    ('ja', 'Nodes::ArtnetTimeCodeDecoderInterface', '偏移:'): 'オフセット:',
    ('fr', 'Nodes::ArtnetTimeCodeDecoderInterface', '偏移:'): 'Décalage :',
    ('ja', 'Nodes::ArtnetTimeCodeGeneratorInterface', '偏移:'): 'オフセット:',
    ('fr', 'Nodes::ArtnetTimeCodeGeneratorInterface', '偏移:'): 'Décalage :',
    ('ja', 'Nodes::ArtnetTimeCodeGeneratorInterface', '类型:'): 'タイプ:',
    ('fr', 'Nodes::ArtnetTimeCodeGeneratorInterface', '类型:'): 'Type :',
    ('ja', 'Nodes::ArtnetTimeCodeGeneratorInterface', '重置'): 'リセット',
    ('fr', 'Nodes::Nodes::ArtnetTimeCodeGeneratorInterface', '重置'): 'Réinitialiser',
    ('ja', 'Nodes::ArtnetTimeCodeGeneratorInterface', '重置'): 'リセット',
    ('fr', 'Nodes::ArtnetTimeCodeGeneratorInterface', '重置'): 'Réinitialiser',
    ('ja', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK が利用できないため、マシンコードを取得できません',
    ('fr', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK indisponible : impossible d\u2019obtenir le code machine',
    ('ja', 'SettingWidget', '复制'): 'コピー',
    ('fr', 'SettingWidget', '复制'): 'Copier',
    ('ja', 'SettingWidget', '机器码:'): 'マシンコード:',
    ('fr', 'SettingWidget', '机器码:'): 'Code machine :',
    ('ja', 'SettingWidget', '立即激活'): '今すぐアクティベート',
    ('fr', 'SettingWidget', '立即激活'): 'Activer maintenant',
    ('ja', 'SettingWidget', '授权已生效。'): 'ライセンスが有効になりました。',
    ('fr', 'SettingWidget', '授权已生效。'): 'Licence activée.',
    ('ja', 'SettingWidget', '打开授权页失败，请重试。'): 'ライセンスページを開けませんでした。再試行してください。',
    ('fr', 'SettingWidget', '打开授权页失败，请重试。'): 'Échec de l\u2019ouverture de la page de licence, réessayer.',
    ('ja', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'ライセンスページはすでに開いています。ブラウザで操作を完了してください。',
    ('fr', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'Une page de licence est déjà ouverte ; terminer l\u2019opération dans le navigateur.',
    ('ja', 'SettingWidget', '启动时提示恢复自动保存:'): '起動時に自動保存の復元を確認:',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Demander la restauration de la sauvegarde auto au démarrage :',
    ('ja', 'SettingWidget', '上次异常退出后，启动时弹窗询问是否恢复自动保存的版本。关闭后不再弹窗，直接按正常方式加载（自动保存本身不受影响）。频繁强杀进程做测试时可关闭。'):
        '前回異常終了した際、起動時に自動保存バージョンの復元を確認するダイアログを表示します。オフにするとダイアログを表示せず通常どおり読み込みます（自動保存自体には影響しません）。強制終了のテストを頻繁に行う場合はオフにできます。',
    ('fr', 'SettingWidget', '上次异常退出后，启动时弹窗询问是否恢复自动保存的版本。关闭后不再弹窗，直接按正常方式加载（自动保存本身不受影响）。频繁强杀进程做测试时可关闭。'):
        'Après une sortie anormale, une fenêtre demande au démarrage si la version sauvegardée automatiquement doit être restaurée. Désactivé, la fenêtre n\u2019apparaît plus et le chargement se fait normalement (la sauvegarde automatique n\u2019est pas affectée). À désactiver si vous tuez souvent le processus pour tester.',
    ('ja', 'SettingWidget', '点击"立即激活"将在浏览器打开授权页，使用手机扫码即可完成激活； 无法联网的机器，可导入运营签发的授权文件(.lic)完成授权。'):
        '「今すぐアクティベート」をクリックするとブラウザでライセンスページが開き、スマホで QR コードを読み取って認証できます；オフラインのマシンは運営者発行のライセンスファイル（.lic）をインポートして認証できます。',
    ('fr', 'SettingWidget', '点击"立即激活"将在浏览器打开授权页，使用手机扫码即可完成激活； 无法联网的机器，可导入运营签发的授权文件(.lic)完成授权。'):
        'Cliquer « Activer maintenant » ouvre la page de licence dans le navigateur ; scanner le QR code avec un téléphone pour activer. Pour les machines hors ligne, importer le fichier de licence (.lic) émis par l\u2019opérateur.',
    ('ja', 'SettingWidget', '开放 REST v1 接口（/api/v1/graph、/api/v1/tasks），供 MCP 与外部工具增量编辑节点图。 默认关闭；切换即时生效，无需重启。仅本机 MCP 工具'):
        'REST v1 API（/api/v1/graph、/api/v1/tasks）を公開し、MCP と外部ツールによるノードグラフの増分編集を可能にします。既定はオフ；切替は即時反映、再起動不要。ローカル MCP ツールのみ',
    ('fr', 'SettingWidget', '开放 REST v1 接口（/api/v1/graph、/api/v1/tasks），供 MCP 与外部工具增量编辑节点图。 默认关闭；切换即时生效，无需重启。仅本机 MCP 工具'):
        'Exposer l\u2019API REST v1 (/api/v1/graph, /api/v1/tasks) pour l\u2019édition incrémentale du graphe par MCP et les outils externes. Désactivé par défaut ; le basculement est immédiat, sans redémarrage. Outils MCP locaux uniquement',
    ('ja', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK が利用できず、マシンコードを取得できません',
    ('fr', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK indisponible, impossible d\u2019obtenir le code machine',
    ('ja', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK が利用できないため、マシンコードを取得できません',
    ('fr', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK indisponible : impossible d\u2019obtenir le code machine',
    ('ja', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK が利用できないためマシンコードを取得できません',
    ('fr', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK indisponible : impossible d\u2019obtenir le code machine',
    ('ja', 'SettingWidget', '未完成授权或授权校验未通过'): 'ライセンスが未完了または検証に失敗しました',
    ('fr', 'LicenseManager', '未完成授权或授权校验未通过'): 'Licence incomplète ou validation échouée',
    ('ja', 'LicenseManager', '未完成授权或授权校验未通过'): 'ライセンスが未完了または検証に失敗しました',
    ('fr', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'Une page de licence est déjà ouverte ; terminer l\u2019opération dans le navigateur.',
    ('ja', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'ライセンスページがすでに開いています。ブラウザで操作を完了してください。',
    ('ja', 'SettingWidget', '打开授权页失败，请重试。'): 'ライセンスページを開けませんでした。再試行してください。',
    ('fr', 'SettingWidget', '打开授权页失败，请重试。'): 'Échec de l\u2019ouverture de la page de licence, réessayer.',
    ('ja', 'SettingWidget', '打开授权页失败，请重试。'): 'ライセンスページを開けませんでした。再試行してください。',
    ('fr', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK indisponible : impossible d\u2019obtenir le code machine',
    ('fr', 'SettingWidget', '复制'): 'Copier',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Demander la restauration de la sauvegarde auto au démarrage :',
    ('fr', 'SettingWidget', '立即激活'): 'Activer maintenant',
    ('fr', 'SettingWidget', '授权已生效。'): 'Licence activée.',
    ('fr', 'SettingWidget', '机器码:'): 'Code machine :',
    ('ja', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK が利用できないため、マシンコードを取得できません',
    ('fr', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'Une page de licence est déjà ouverte ; terminer l\u2019opération dans le navigateur.',
    ('ja', 'SettingWidget', '启动时提示恢复自动保存:'): '起動時に自動保存の復元を確認する:',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Demander la restauration de la sauvegarde auto au démarrage :',
    ('ja', 'SettingWidget', '复制'): 'コピー',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Demander la restauration de la sauvegarde auto au démarrage :',
    ('ja', 'SettingWidget', '复制'): 'コピー',
    ('fr', 'SettingWidget', '复制'): 'Copier',
    ('ja', 'SettingWidget', '机器码:'): 'マシンコード:',
    ('fr', 'SettingWidget', '授权已生效。'): 'Licence activée.',
    ('fr', 'SettingWidget', '机器码:'): 'Code machine :',
    ('ja', 'SettingWidget', '立即激活'): '今すぐアクティベート',
    ('fr', 'SettingWidget', '未完成授权或授权校验未通过'): 'Licence incomplète ou validation échouée',
    ('ja', 'LicenseManager', '未完成授权或授权校验未通过'): 'ライセンスが未完了または検証に失敗しました',
    ('fr', 'LicenseManager', '未完成授权或授权校验未通过'): 'Licence incomplète ou validation non passée',
    ('ja', 'SettingWidget', '授权已生效。'): 'ライセンスが有効になりました。',
    ('fr', 'SettingWidget', '授权已生效。'): 'Licence activée.',
    ('ja', 'SettingWidget', '机器码:'): 'マシンコード:',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Proposer la restauration de la sauvegarde auto au démarrage :',
    ('fr', 'SettingWidget', '复制'): 'Copier',
    ('ja', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'ライセンスページはすでに開いています。ブラウザで操作を完了してください。',
    ('fr', 'SettingWidget', '打开授权页失败，请重试。'): 'Échec de l\u2019ouverture de la page de licence, réessayer.',
    ('ja', 'SettingWidget', '打开授权页失败，请重试。'): 'ライセンスページを開けませんでした。再試行してください。',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Proposer la restauration de la sauvegarde auto au démarrage :',
    ('ja', 'SettingWidget', '立即激活'): '今すぐアクティベート',
    ('fr', 'SettingWidget', '授权已生效。'): 'Licence activée.',
    ('ja', 'SettingWidget', '机器码:'): 'マシンコード:',
    ('fr', 'SettingWidget', '授权已生效。'): 'Licence activée.',
    ('fr', 'SettingWidget', '机器码:'): 'Code machine :',
    ('ja', 'SettingWidget', '授权已生效。'): 'ライセンスが有効になりました。',
    ('fr', 'SettingWidget', '打开授权页失败，请重试。'): 'Échec de l\u2019ouverture de la page de licence, réessayer.',
    ('ja', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'ライセンスページはすでに開いています。ブラウザで操作を完了してください。',
    ('ja', 'SettingWidget', '启动时提示恢复自动保存:'): '起動時に自動保存の復元を確認する:',
    ('fr', 'SettingWidget', '机器码:'): 'Code machine :',
    ('ja', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK が利用できないため、マシンコードを取得できません',
    ('fr', 'SettingWidget', 'SDK 不可用，无法获取机器码'): 'SDK indisponible : impossible d\u2019obtenir le code machine',
    ('fr', 'SettingWidget', '立即激活'): 'Activer maintenant',
    ('ja', 'SettingWidget', '启动时提示恢复自动保存:'): '起動時に自動保存の復元を確認する:',
    ('fr', 'SettingWidget', '复制'): 'Copier',
    ('fr', 'SettingWidget', '启动时提示恢复自动保存:'): 'Proposer la restauration de la sauvegarde auto au démarrage :',
    ('ja', 'SettingWidget', '授权已生效。'): 'ライセンスが有効になりました。',
    ('ja', 'SettingWidget', '机器码:'): 'マシンコード:',
    ('fr', 'SettingWidget', '打开授权页失败，请重试。'): 'Échec de l\u2019ouverture de la page de licence, réessayer.',
    ('ja', 'SettingWidget', '打开授权页失败，请重试。'): 'ライセンスページを開けませんでした。再試行してください。',
    ('fr', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'Une page de licence est déjà en cours d\u2019ouverture ; terminer l\u2019opération dans le navigateur.',
    ('ja', 'SettingWidget', '已有授权页在打开中，请在浏览器完成操作。'): 'ライセンスページが既に開いています。ブラウザで操作を完了してください。',
    ('ja', 'SettingWidget', '上次异常退出后，启动时弹窗询问是否恢复自动保存的版本。关闭后不再弹窗，直接按正常方式加载（自动保存本身不受影响）。频繁强杀进程做测试时可关闭。'):
        '前回異常終了した際、起動時に自動保存バージョンの復元を確認するダイアログを表示します。オフにするとダイアログを表示せず通常どおり読み込みます（自動保存自体には影響しません）。強制終了テストを頻繁に行う場合はオフにできます。',
    ('fr', 'SettingWidget', '上次异常退出后，启动时弹窗询问是否恢复自动保存的版本。关闭后不再弹窗，直接按正常方式加载（自动保存本身不受影响）。频繁强杀进程做测试时可关闭。'):
        'Après une sortie anormale, une fenêtre demande au démarrage si la version sauvegardée automatiquement doit être restaurée. Désactivé, plus aucune fenêtre : chargement normal (la sauvegarde auto n\u2019est pas affectée). À désactiver si vous tuez fréquemment le processus pour tester.',
    ('fr', 'SettingWidget', '开放 REST v1 接口（/api/v1/graph、/api/v1/tasks），供 MCP 与外部工具增量编辑节点图。 默认关闭；切换即时生效，无需重启。仅本机 MCP 工具'):
        'API REST v1 ouverte (/api/v1/graph, /api/v1/tasks) pour l\u2019édition incrémentale du graphe de nœuds par MCP et les outils externes. Désactivé par défaut ; le basculement est immédiat, sans redémarrage. Outils MCP locaux uniquement',
    ('ja', 'SettingWidget', '开放 REST v1 接口（/api/v1/graph、/api/v1/tasks），供 MCP 与外部工具增量编辑节点图。 默认关闭；切换即时生效，无需重启。仅本机 MCP 工具'):
        'REST v1 API（/api/v1/graph、/api/v1/tasks）を開放し、MCP と外部ツールによるノードグラフの増分編集を可能にします。既定はオフ；切替は即時反映、再起動不要。ローカル MCP ツールのみ',
    ('ja', 'SettingWidget', '点击"立即激活"将在浏览器打开授权页，使用手机扫码即可完成激活； 无法联网的机器，可导入运营签发的授权文件(.lic)完成授权。'):
        '「今すぐアクティベート」をクリックするとブラウザでライセンスページが開き、スマホで QR コードを読み取ってアクティベートできます；オフラインのマシンは運営者発行のライセンスファイル（.lic）をインポートして認証できます。',
    ('fr', 'SettingWidget', '点击"立即激活"将在浏览器打开授权页，使用手机扫码即可完成激活； 无法联网的机器，可导入运营签发的授权文件(.lic)完成授权。'):
        'Cliquer « Activer maintenant » ouvre la page de licence dans le navigateur ; activer en scannant le QR code avec un téléphone. Machine hors ligne : importer le fichier de licence (.lic) délivré par l\u2019exploitant.',
    ('ja', 'MenuBarWidget', '未找到系统信息工具： %1 请确认部署目录包含 SysInfoViewer.exe。'):
        'システム情報ツールが見つかりません： %1 デプロイフォルダに SysInfoViewer.exe が含まれているか確認してください。',
    ('fr', 'MenuBarWidget', '未找到系统信息工具： %1 请确认部署目录包含 SysInfoViewer.exe。'):
        'Outil d\u2019infos système introuvable : %1 vérifier que le répertoire de déploiement contient SysInfoViewer.exe.',
    ('ja', 'Plugin', 'AudioDSP：自动扫描 plugins/Faust 目录，每个 .dsp 注册为一个音频处理节点'):
        'AudioDSP：plugins/Faust ディレクトリを自動スキャンし、各 .dsp をオーディオ処理ノードとして登録します',
    ('fr', 'Plugin', 'AudioDSP：自动扫描 plugins/Faust 目录，每个 .dsp 注册为一个音频处理节点'):
        'AudioDSP : scanne automatiquement le dossier plugins/Faust ; chaque .dsp est enregistré comme nœud de traitement audio',
    ('ja', 'Plugin', '等待'): 'ウェイト',
    ('fr', 'Plugin', '等待'): 'Attente',
    ('ja', 'QObject', '标准视频'): '標準ビデオ',
    ('fr', 'QObject', '标准视频'): 'Vidéo standard',
    ('ja', 'ms::Curve1DClipSection', '点 %1'): '点 %1',
    ('ja', 'ms::Curve2DClipSection', '点 %1'): '点 %1',
    ('ja', 'ms::CurveClipSection', '点 %1'): '点 %1',
    ('fr', 'ms::Curve1DClipSection', '点 %1'): 'Point %1',
    ('fr', 'ms::Curve2DClipSection', '点 %1'): 'Point %1',
    ('fr', 'ms::CurveClipSection', '点 %1'): 'Point %1',
    ('ja', 'ms::Curve1DClipSection', '添加点'): '点を追加',
    ('ja', 'ms::Curve2DClipSection', '添加点'): '点を追加',
    ('ja', 'ms::CurveClipSection', '添加点'): '点を追加',
    ('fr', 'ms::Curve1DClipSection', '添加点'): 'Ajouter un point',
    ('fr', 'ms::Curve2DClipSection', '添加点'): 'Ajouter un point',
    ('fr', 'ms::CurveClipSection', '添加点'): 'Ajouter un point',
    ('ja', 'ms::Curve1DClipSection', '删除点'): '点を削除',
    ('ja', 'ms::Curve2DClipSection', '删除点'): '点を削除',
    ('ja', 'ms::CurveClipSection', '删除点'): '点を削除',
    ('fr', 'ms::Curve1DClipSection', '删除点'): 'Supprimer le point',
    ('fr', 'ms::Curve2DClipSection', '删除点'): 'Supprimer le point',
    ('fr', 'ms::CurveClipSection', '删除点'): 'Supprimer le point',
    ('ja', 'ms::Curve1DClipSection', '适应视图'): '表示を合わせる',
    ('ja', 'ms::Curve2DClipSection', '适应视图'): '表示を合わせる',
    ('ja', 'ms::CurveClipSection', '适应视图'): '表示を合わせる',
    ('fr', 'ms::Curve1DClipSection', '适应视图'): 'Ajuster la vue',
    ('fr', 'ms::Curve2DClipSection', '适应视图'): 'Ajuster la vue',
    ('fr', 'ms::CurveClipSection', '适应视图'): 'Ajuster la vue',
    ('ja', 'ms::Curve2DClipSection', '闭合'): '閉じる',
    ('fr', 'ms::Curve2DClipSection', '闭合'): 'Fermée',
    ('ja', 'ms::CurveClipSection', '闭合'): '閉じる',
    ('fr', 'ms::CurveClipSection', '闭合'): 'Fermée',
    ('ja', 'ms::CurveClipSection', '三维曲线'): '3D カーブ',
    ('fr', 'ms::CurveClipSection', '三维曲线'): 'Courbe 3D',
    ('ja', 'ms::CurveClipSection', '输出 [%1, %2, %3]'): '出力 [%1, %2, %3]',
    ('fr', 'ms::CurveClipSection', '输出 [%1, %2, %3]'): 'Sortie [%1, %2, %3]',
    ('ja', 'ms::JumpClipSection', ' 秒'): ' 秒',
    ('fr', 'ms::JumpClipSection', ' 秒'): ' s',
    ('ja', 'ms::WaitClipSection', ' 秒'): ' 秒',
    ('fr', 'ms::WaitClipSection', ' 秒'): ' s',
    ('ja', 'ms::WaitClipSection', '等待'): 'ウェイト',
    ('fr', 'ms::WaitClipSection', '等待'): 'Attente',
    ('ja', 'Plugin', '等待'): 'ウェイト',
    ('fr', 'Plugin', '等待'): 'Attente',
    ('ja', 'ms::TriggerClipSection', '指令'): 'コマンド',
    ('fr', 'ms::TriggerClipSection', '指令'): 'Commandes',
    ('ja', 'ms::TriggerClipSection', '播放头进入片段时按顺序发送以下指令（上升沿触发一次）'):
        '再生ヘッドがクリップに入ると以下のコマンドを順に送信します（立ち上がりエッジで 1 回）',
    ('fr', 'ms::TriggerClipSection', '播放头进入片段时按顺序发送以下指令（上升沿触发一次）'):
        'Ces commandes sont envoyées dans l\u2019ordre à l\u2019entrée de la tête de lecture (un flanc montant = un envoi)',
    ('ja', 'ms::TriggerClipSection', '立即发送当前列表中的全部指令（与播放触发同一入口）'):
        'リスト内の全コマンドを直ちに送信（再生トリガーと同じ入口）',
    ('fr', 'ms::TriggerClipSection', '立即发送当前列表中的全部指令（与播放触发同一入口）'):
        'Envoyer immédiatement toutes les commandes de la liste (même entrée que le déclencheur de lecture)',
    ('ja', 'ms::CurveClipSection', '播放期间按曲线位置逐帧发送'):
        '再生中はカーブ位置を毎フレーム送信',
    ('fr', 'ms::CurveClipSection', '播放期间按曲线位置逐帧发送'):
        'Pendant la lecture, envoyer la position de la courbe à chaque image',
    # ---- 多行源文（源文含真实换行，键必须逐字一致）----
    ('ja', 'MenuBarWidget', '未找到系统信息工具：\n%1\n请确认部署目录包含 SysInfoViewer.exe。'):
        'システム情報ツールが見つかりません：\n%1\nデプロイフォルダに SysInfoViewer.exe が含まれているか確認してください。',
    ('fr', 'MenuBarWidget', '未找到系统信息工具：\n%1\n请确认部署目录包含 SysInfoViewer.exe。'):
        'Outil d\u2019infos système introuvable :\n%1\nvérifier que le répertoire de déploiement contient SysInfoViewer.exe.',
    ('ja', 'SettingWidget', '开放 REST v1 接口（/api/v1/graph、/api/v1/tasks），供 MCP 与外部工具增量编辑节点图。\n默认关闭；切换即时生效，无需重启。仅本机 MCP 工具或可信局域网内建议开启。'):
        'REST v1 API（/api/v1/graph、/api/v1/tasks）を開放し、MCP と外部ツールによるノードグラフの増分編集を可能にします。\n既定はオフ；切替は即時反映、再起動不要。ローカル MCP ツールまたは信頼できる LAN 内でのみ有効化を推奨。',
    ('fr', 'SettingWidget', '开放 REST v1 接口（/api/v1/graph、/api/v1/tasks），供 MCP 与外部工具增量编辑节点图。\n默认关闭；切换即时生效，无需重启。仅本机 MCP 工具或可信局域网内建议开启。'):
        'API REST v1 ouverte (/api/v1/graph, /api/v1/tasks) pour l\u2019édition incrémentale du graphe par MCP et les outils externes.\nDésactivée par défaut ; le basculement est immédiat, sans redémarrage. À activer uniquement pour les outils MCP locaux ou un LAN de confiance.',
    ('ja', 'SettingWidget', '点击"立即激活"将在浏览器打开授权页，使用手机扫码即可完成激活；\n无法联网的机器，可导入运营签发的授权文件(.lic)完成授权。'):
        '「今すぐアクティベート」をクリックするとブラウザでライセンスページが開き、スマホで QR コードを読み取ると認証できます；\nオフラインのマシンは運営者発行のライセンスファイル（.lic）をインポートして認証できます。',
    ('fr', 'SettingWidget', '点击"立即激活"将在浏览器打开授权页，使用手机扫码即可完成激活；\n无法联网的机器，可导入运营签发的授权文件(.lic)完成授权。'):
        'Cliquer « Activer maintenant » ouvre la page de licence dans le navigateur ; scanner le QR code avec un téléphone pour activer.\nMachine hors ligne : importer le fichier de licence (.lic) délivré par l\u2019opérateur.',
    # ---- Live clip 接入方式下拉（注册表显示名，2026-12-24）----
    ('ja', 'ms::LiveClipSection', 'NDI 源'): 'NDI ソース',
    ('fr', 'ms::LiveClipSection', 'NDI 源'): 'Source NDI',
    ('ja', 'ms::LiveClipSection', '窗口捕获'): 'ウィンドウキャプチャ',
    ('fr', 'ms::LiveClipSection', '窗口捕获'): 'Capture de fenêtre',
    ('ja', 'ms::LiveClipSection', 'Spout 纹理'): 'Spout テクスチャ',
    ('fr', 'ms::LiveClipSection', 'Spout 纹理'): 'Texture Spout',
    ('ja', 'ms::LiveClipSection', '显示器捕获'): 'ディスプレイキャプチャ',
    ('fr', 'ms::LiveClipSection', '显示器捕获'): 'Capture d\u2019écran',
    ('ja', 'ms::LiveClipSection', '摄像头'): 'カメラ',
    ('fr', 'ms::LiveClipSection', '摄像头'): 'Caméra',
    ('ja', 'ms::LiveClipSection', '网络流'): 'ネットワークストリーム',
    ('fr', 'ms::LiveClipSection', '网络流'): 'Flux réseau',
    # ---- Condition 条件跳转片段（2026-12-24）----
    ('ja', 'Plugin', '条件'): 'コンディション',
    ('fr', 'Plugin', '条件'): 'Condition',
    ('ja', 'Plugin', '（条件片段无需媒体文件）'): '（コンディションクリップはメディアファイル不要）',
    ('fr', 'Plugin', '（条件片段无需媒体文件）'): '(les clips condition n\u2019ont pas besoin de fichier média)',
    ('ja', 'ms::ConditionClipSection', '条件跳转'): 'コンディションジャンプ',
    ('fr', 'ms::ConditionClipSection', '条件跳转'): 'Saut conditionnel',
    ('ja', 'ms::ConditionClipSection', '类似 switch…case…default：状态地址取当前值（$input），自上而下首条成立的 JS 表达式即跳其目标；全部不成立走「未命中」。状态值由外部控制（OSC/HTTP/控件）写入。'):
        'switch…case…default のように：ステータスアドレスは単一の現在値（$input）を取り、条件はJS式として上から順に評価され、最初に成立した条件のジャンプ先へ移動します。すべて不成立なら「未命中」（default）へ移動します。ステータス値は外部制御（OSC/HTTP/ウィジェット）から書き込まれます。',
    ('fr', 'ms::ConditionClipSection', '类似 switch…case…default：状态地址取当前值（$input），自上而下首条成立的 JS 表达式即跳其目标；全部不成立走「未命中」。状态值由外部控制（OSC/HTTP/控件）写入。'):
        'Comme switch…case…default : l\u2019adresse d\u2019état porte une seule valeur courante ($input) ; les conditions, évaluées de haut en bas comme expressions JS, la première satisfaite saute vers sa cible ; si aucune ne l\u2019est, la branche par défaut (sans correspondance) s\u2019applique. La valeur d\u2019état est écrite par le contrôle externe (OSC/HTTP/widgets).',
    ('ja', 'ms::ConditionClipSection', 'JS 表达式（如 $input > 5）'): 'JS式（例：$input > 5）',
    ('fr', 'ms::ConditionClipSection', 'JS 表达式（如 $input > 5）'): 'Expression JS (ex. $input > 5)',
    ('ja', 'ms::ConditionClipSection', 'JS 表达式：$input = 状态地址当前值，为真即命中（如 $input > 5、$input == \'go\'、String($input).includes(\'x\')）'):
        'JS式：$input = ステータスアドレスの現在値。真と評価された行がヒットします（例：$input > 5、$input == \'go\'、String($input).includes(\'x\')）',
    ('fr', 'ms::ConditionClipSection', 'JS 表达式：$input = 状态地址当前值，为真即命中（如 $input > 5、$input == \'go\'、String($input).includes(\'x\')）'):
        'Expression JS : $input = valeur courante de l\u2019adresse d\u2019état ; la ligne est satisfaite si l\u2019évaluation est vraie (ex. $input > 5, $input == \'go\', String($input).includes(\'x\'))',
    ('ja', 'ms::ConditionClipSection', '状态地址'): 'ステータスアドレス',
    ('fr', 'ms::ConditionClipSection', '状态地址'): 'Adresse d\u2019état',
    ('ja', 'ms::ConditionClipSection', '存在（地址已写入）'): '存在（アドレス書き込み済み）',
    ('fr', 'ms::ConditionClipSection', '存在（地址已写入）'): 'Existe (adresse écrite)',
    ('ja', 'ms::ConditionClipSection', '未命中时跳转'): '未命中時ジャンプ先',
    ('fr', 'ms::ConditionClipSection', '未命中时跳转'): 'Si aucune condition remplie, sauter vers',
    ('ja', 'ms::ConditionClipSection', '包含'): '含む',
    ('fr', 'ms::ConditionClipSection', '包含'): 'Contient',
    ('ja', 'ms::ConditionClipSection', '不包含'): '含まない',
    ('fr', 'ms::ConditionClipSection', '不包含'): 'Ne contient pas',
    ('ja', 'ms::ConditionClipSection', '开头为'): '前方一致',
    ('fr', 'ms::ConditionClipSection', '开头为'): 'Commence par',
    ('ja', 'ms::ConditionClipSection', '结尾为'): '後方一致',
    ('fr', 'ms::ConditionClipSection', '结尾为'): 'Se termine par',
    ('ja', 'ms::ConditionClipSection', '添加条件'): '条件を追加',
    ('fr', 'ms::ConditionClipSection', '添加条件'): 'Ajouter une condition',
    ('ja', 'ms::ConditionClipSection', '删除本条件'): 'この条件を削除',
    ('fr', 'ms::ConditionClipSection', '删除本条件'): 'Supprimer cette condition',
    ('ja', 'ms::ConditionClipSection', '当前值: （未设置观察地址）'): '現在値：（監視アドレス未設定）',
    ('fr', 'ms::ConditionClipSection', '当前值: （未设置观察地址）'): 'Valeur actuelle : (aucune adresse observée)',
    ('ja', 'ms::ConditionClipSection', '当前值: %1'): '現在値 : %1',
    ('fr', 'ms::ConditionClipSection', '当前值: %1'): 'Valeur actuelle : %1',
    ('ja', 'ms::ConditionClipSection', '当前值: （尚未收到）'): '現在値：（未受信）',
    ('fr', 'ms::ConditionClipSection', '当前值: （尚未收到）'): 'Valeur actuelle : (pas encore reçue)',
    ('ja', 'ms::ConditionClipSection', '不跳转（继续播放）'): 'ジャンプしない（再生継続）',
    ('fr', 'ms::ConditionClipSection', '不跳转（继续播放）'): 'Pas de saut (continuer la lecture)',
    ('ja', 'ms::ConditionClipSection', '条件 %1'): '条件 %1',
    ('fr', 'ms::ConditionClipSection', '条件 %1'): 'Condition %1',
    # ---- WakeOnLanNode（2026-12-24）----
    ('ja', 'Nodes::WakeOnLanInterface', 'Target computer NIC MAC address (hex)'): '対象コンピューターの NIC MAC アドレス（16進数）',
    ('fr', 'Nodes::WakeOnLanInterface', 'Target computer NIC MAC address (hex)'): 'Adresse MAC de la carte réseau de l’ordinateur cible (hexadécimal)',
    ('ja', 'Nodes::WakeOnLanInterface', 'UDP broadcast address, e.g. 255.255.255.255 or 192.168.1.255'): 'UDP ブロードキャストアドレス（例: 255.255.255.255 または 192.168.1.255）',
    ('fr', 'Nodes::WakeOnLanInterface', 'UDP broadcast address, e.g. 255.255.255.255 or 192.168.1.255'): 'Adresse de diffusion UDP, ex. 255.255.255.255 ou 192.168.1.255',
    ('ja', 'Nodes::WakeOnLanInterface', 'UDP destination port (usually 9 or 7)'): 'UDP 宛先ポート（通常 9 または 7）',
    ('fr', 'Nodes::WakeOnLanInterface', 'UDP destination port (usually 9 or 7)'): 'Port UDP de destination (généralement 9 ou 7)',
    ('ja', 'Nodes::WakeOnLanInterface', 'Number of magic packets per trigger'): '1 回のトリガーで送信するマジックパケット数',
    ('fr', 'Nodes::WakeOnLanInterface', 'Number of magic packets per trigger'): 'Nombre de paquets magiques par déclenchement',
    ('ja', 'Nodes::WakeOnLanInterface', 'Delay between repeated packets'): '繰り返し送信の間隔',
    ('fr', 'Nodes::WakeOnLanInterface', 'Delay between repeated packets'): 'Délai entre les paquets répétés',
    ('ja', 'Nodes::WakeOnLanInterface', 'Send'): '送信',
    ('fr', 'Nodes::WakeOnLanInterface', 'Send'): 'Envoyer',
    ('ja', 'Nodes::WakeOnLanInterface', 'Send a Wake-on-LAN magic packet now'): '今すぐ Wake-on-LAN マジックパケットを送信',
    ('fr', 'Nodes::WakeOnLanInterface', 'Send a Wake-on-LAN magic packet now'): 'Envoyer maintenant un paquet magique Wake-on-LAN',
    ('ja', 'Plugin', '通过 UDP 广播发送魔术包唤醒局域网电脑'): 'UDP ブロードキャストでマジックパケットを送信し、LAN 内のコンピューターを起動',
    ('fr', 'Plugin', '通过 UDP 广播发送魔术包唤醒局域网电脑'): 'Réveiller les ordinateurs du LAN en envoyant des paquets magiques en diffusion UDP',
}

def lookup(lang, ctx, src):
    for (l, c, s), t in EXTRA.items():
        if l == lang and (c == '*' or c == ctx) and (s == '*' or s == src):
            return t
    return None

def snapshot(lang):
    en = ET.parse('res/translations/flow_en.ts').getroot()
    p = 'res/translations/flow_%s.ts' % lang
    tree = ET.parse(p)
    root = tree.getroot()

    # flow_en 现行词条集合（保序）
    en_ctxs = []
    for ctx in en.iter('context'):
        cname = ctx.find('name').text
        srcs = [m.find('source').text for m in ctx.iter('message') if m.find('source') is not None]
        en_ctxs.append((cname, srcs))

    added, removed, refilled = 0, 0, 0
    for cname, srcs in en_ctxs:
        tctx = None
        for ctx in root.iter('context'):
            if ctx.find('name').text == cname:
                tctx = ctx
                break
        if tctx is None:
            tctx = ET.Element('context')
            ET.SubElement(tctx, 'name').text = cname
            root.append(tctx)
        have = set()
        for m in list(tctx.findall('message')):
            s = m.find('source')
            if s is None or s.text not in srcs:
                tctx.remove(m)  # flow_en 已删，快照同步删
                removed += 1
            else:
                have.add(s.text)
        for src in srcs:
            if src in have:
                continue
            m = ET.SubElement(tctx, 'message')
            ET.SubElement(m, 'source').text = src
            tr = ET.SubElement(m, 'translation')
            t = lookup(lang, cname, src)
            if t is None and lang == 'zh_TW':
                t = CC.convert(src)
            if t is not None:
                tr.text = t
            else:
                tr.set('type', 'unfinished')
            added += 1
        # 回填：已存在但仍是 unfinished 的词条（上轮无映射留下的洞）
        for m in tctx.findall('message'):
            tr = m.find('translation')
            if tr is None or tr.get('type') != 'unfinished':
                continue
            src = m.find('source').text
            t = lookup(lang, cname, src)
            if t is None and lang == 'zh_TW':
                t = CC.convert(src)
            if t is not None:
                tr.text = t
                del tr.attrib['type']
                refilled += 1

    # 空 context 清理
    for ctx in list(root.iter('context')):
        if len(ctx.findall('message')) == 0:
            root.remove(ctx)
    tree.write(p, encoding='utf-8', xml_declaration=True)
    total = sum(len(c.findall('message')) for c in root.iter('context'))
    unfin = sum(1 for c in root.iter('context') for m in c.iter('message')
                if m.find('translation') is not None and m.find('translation').get('type') == 'unfinished')
    print('[%s] added=%d removed=%d refilled=%d total=%d unfinished=%d' % (lang, added, removed, refilled, total, unfin))

for lang in (sys.argv[1:] or ['ja', 'zh_TW', 'fr']):
    snapshot(lang)
