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
    ('ja', 'Plugin', '空间音频渲染'): '空间オーディオレンダリング',
    ('fr', 'Plugin', '空间音频渲染'): 'Rendu audio spatial',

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
