import type { ConfigFieldSchema } from "../../../types";
import { CHART2D_DEFAULTS } from "../../../common/chart/chart-2d-entity";
import { CHART3D_DEFAULTS } from "../../../common/chart/chart-3d-entity";
import { XY_PAD_DEFAULTS } from "../../../common/entity/xy-pad";
import { CONTENT_LAYOUT_FIELD, CARD_CONTENT_SECTION, entityCardSchema } from "./card-common-schemas";
import { t } from "../../../common/i18n/i18n";

const DEFAULT_PATH_BADGE_POINTS = [
  { x: 10, y: 88 },
  { x: 28, y: 18 },
  { x: 72, y: 18 },
  { x: 90, y: 88 },
];

const DEFAULT_PATH_ELEMENT_BADGES = [
  {
    type: "entity",
    entity: "/demo/path_progress",
    name: t("轨迹点 1"),
    icon: "mdi:robot-industrial",
    color: "accent",
    show_icon: true,
    show_name: false,
    show_state: false,
  },
];

const CHART2D_APPEARANCE_FIELDS: ConfigFieldSchema[] = [
  { name: "bg_color", label: t("背景色"), type: "color", optional: true },
];

const CHART2D_AXIS_FIELDS: ConfigFieldSchema[] = [
  { name: "x_label", label: t("X 轴标签"), type: "text", optional: true, placeholder: CHART2D_DEFAULTS.x_label },
  { name: "y_label", label: t("Y 轴标签"), type: "text", optional: true, placeholder: CHART2D_DEFAULTS.y_label },
  { name: "show_axes", label: t("显示坐标轴"), type: "boolean" },
  { name: "show_grid", label: t("显示网格线"), type: "boolean" },
];

const CHART2D_DATA_FIELDS: ConfigFieldSchema[] = [
  {
    name: "max_points",
    label: t("最大点数"),
    type: "number",
    helper: t("超出后丢弃最旧的数据点"),
  },
];

const CHART3D_APPEARANCE_FIELDS: ConfigFieldSchema[] = [
  { name: "bg_color", label: t("背景色"), type: "color", optional: true },
];

const CHART3D_AXIS_FIELDS: ConfigFieldSchema[] = [
  { name: "x_label", label: t("X 轴标签"), type: "text", optional: true, placeholder: CHART3D_DEFAULTS.x_label },
  { name: "y_label", label: t("Y 轴标签"), type: "text", optional: true, placeholder: CHART3D_DEFAULTS.y_label },
  { name: "z_label", label: t("Z 轴标签"), type: "text", optional: true, placeholder: CHART3D_DEFAULTS.z_label },
  { name: "show_axes", label: t("显示坐标轴"), type: "boolean" },
  { name: "auto_rotate", label: t("自动旋转"), type: "boolean" },
];

const CHART3D_DATA_FIELDS: ConfigFieldSchema[] = [
  {
    name: "max_points",
    label: t("最大点数"),
    type: "number",
    helper: t("超出后丢弃最旧的数据点"),
  },
];

/** Card config schemas aligned with Home Assistant card editors */
export const CARD_CONFIG_SCHEMAS: Record<string, ConfigFieldSchema[]> = {
  heading: [
    {
      name: "heading_style",
      label: t("样式"),
      type: "select",
      options: [
        { value: "title", label: "Title" },
        { value: "subtitle", label: t("副标题") },
      ],
    },
    { name: "heading", label: t("标题文字"), type: "text", placeholder: t("客厅") },
    { name: "icon", label: t("图标"), type: "icon", placeholder: "mdi:sofa", optional: true },
    { name: "badges", label: t("徽章"), type: "badges" },
  ],

  tile: [
    ...entityCardSchema([
      { name: "hide_state", label: t("隐藏状态"), type: "boolean" },
      CONTENT_LAYOUT_FIELD,
    ]),
  ],

  sensor: [
    ...entityCardSchema([
      { name: "hide_state", label: t("隐藏状态"), type: "boolean" },
      CONTENT_LAYOUT_FIELD,
    ]),
    { name: "unit", label: t("单位"), type: "text", optional: true, placeholder: "°C" },
  ],

  label: [
    ...entityCardSchema([
      { name: "hide_state", label: t("隐藏状态"), type: "boolean" },
      CONTENT_LAYOUT_FIELD,
    ]),
  ],

  switch: [...entityCardSchema([CONTENT_LAYOUT_FIELD])],

  trigger: [...entityCardSchema([CONTENT_LAYOUT_FIELD])],

  mic: [
    {
      name: "entity",
      label: t("端口地址"),
      type: "entity",
      helper: t("绑定 Web Mic 节点的 /port（如 /dataflow/<id>/port）"),
    },
    {
      ...CARD_CONTENT_SECTION,
      schema: [...(CARD_CONTENT_SECTION.schema ?? []), CONTENT_LAYOUT_FIELD],
    },
    {
      name: "host",
      label: t("主机"),
      type: "text",
      optional: true,
      placeholder: t("留空则用当前页面主机名"),
      helper: t("Web Mic 节点所在机器；通常留空"),
    },
    {
      name: "port",
      label: t("备用端口"),
      type: "number",
      optional: true,
      helper: t("端口地址无值时使用（调试用）"),
    },
  ],

  slider: [
    ...entityCardSchema([CONTENT_LAYOUT_FIELD]),
    {
      name: "range",
      label: t("范围"),
      type: "grid",
      schema: [
        { name: "min", label: t("最小值"), type: "number" },
        { name: "max", label: t("最大值"), type: "number" },
        { name: "step", label: t("步进"), type: "number" },
      ],
    },
  ],

  climate: [
    ...entityCardSchema([CONTENT_LAYOUT_FIELD]),
    {
      name: "range",
      label: t("范围"),
      type: "grid",
      schema: [
        { name: "min", label: t("最小值"), type: "number" },
        { name: "max", label: t("最大值"), type: "number" },
        { name: "step", label: t("步进"), type: "number" },
      ],
    },
    { name: "unit", label: t("单位"), type: "text", optional: true, placeholder: "°C" },
  ],

  gain: [
    ...entityCardSchema([CONTENT_LAYOUT_FIELD]),
    {
      name: "range",
      label: t("范围 (dB)"),
      type: "grid",
      schema: [
        { name: "min", label: t("最小值"), type: "number" },
        { name: "max", label: t("最大值"), type: "number" },
        { name: "step", label: t("步进"), type: "number" },
      ],
    },
  ],

  rgba: [...entityCardSchema([CONTENT_LAYOUT_FIELD])],

  hsv: [...entityCardSchema([CONTENT_LAYOUT_FIELD])],

  /** @deprecated use rgba */
  color: [...entityCardSchema([CONTENT_LAYOUT_FIELD])],

  "multi-fader": [
    ...entityCardSchema([
      CONTENT_LAYOUT_FIELD,
      { name: "hide_state", label: t("隐藏状态"), type: "boolean" },
    ]),
    {
      name: "count",
      label: t("维度数量"),
      type: "number",
      helper: t("推杆个数（1–16），输出对应长度的数组"),
    },
    {
      name: "labels",
      label: t("通道标签"),
      type: "text",
      optional: true,
      placeholder: "0,1,2,3",
      helper: t("用逗号分隔，数量不足时从 0 自动补序号"),
    },
    {
      name: "orientation",
      label: t("推杆方向"),
      type: "select",
      options: [
        { value: "vertical", label: t("竖直") },
        { value: "horizontal", label: t("水平") },
      ],
    },
    {
      name: "range",
      label: t("范围"),
      type: "grid",
      schema: [
        { name: "min", label: t("最小值"), type: "number" },
        { name: "max", label: t("最大值"), type: "number" },
        { name: "step", label: t("步进"), type: "number" },
      ],
    },
  ],

  "xy-pad": [
    {
      name: "entity",
      label: t("动作（向量）"),
      type: "entity",
      optional: true,
      helper: t("写入 [x, y] 数组；若同时填写 X/Y 动作则优先使用分动作模式"),
    },
    {
      name: "axes",
      label: t("分动作（可选）"),
      type: "grid",
      schema: [
        {
          name: "entity_x",
          label: t("X 动作"),
          type: "entity",
          optional: true,
        },
        {
          name: "entity_y",
          label: t("Y 动作"),
          type: "entity",
          optional: true,
        },
      ],
    },
    {
      name: "content",
      label: t("内容"),
      type: "section",
      schema: [
        {
          name: "name",
          label: t("名称"),
          type: "text",
          optional: true,
          helper: t("留空则使用地址默认名称"),
        },
        {
          name: "",
          label: "",
          type: "grid",
          gridVariant: "appearance",
          schema: [
            { name: "icon", label: t("图标"), type: "icon", optional: true, compact: true },
            { name: "color", label: t("颜色"), type: "color", compact: true },
          ],
        },
        CONTENT_LAYOUT_FIELD,
        { name: "show_grid", label: t("显示十字线"), type: "boolean" },
        {
          name: "invert_y",
          label: t("Y 轴向上为负"),
          type: "boolean",
          helper: t("开启后触控板顶部对应 y_min"),
        },
        { name: "snap_center", label: t("松手回中"), type: "boolean" },
      ],
    },
    {
      name: "range",
      label: t("范围"),
      type: "grid",
      schema: [
        { name: "x_min", label: t("X 最小"), type: "number" },
        { name: "x_max", label: t("X 最大"), type: "number" },
        { name: "y_min", label: t("Y 最小"), type: "number" },
        { name: "y_max", label: t("Y 最大"), type: "number" },
        { name: "step", label: t("步进"), type: "number" },
      ],
    },
  ],

  cover: [
    ...entityCardSchema([CONTENT_LAYOUT_FIELD]),
    {
      name: "position_count",
      label: t("档位数量"),
      type: "number",
      helper: t("默认生成 0、1、2… 档位；留空自定义 positions 时优先使用 positions"),
    },
  ],

  media: [
    ...entityCardSchema([CONTENT_LAYOUT_FIELD]),
    {
      name: "play_value",
      label: t("播放指令"),
      type: "text",
      optional: true,
      placeholder: "true",
      helper: t("写入地址的值，支持 true / false / 数字 / 字符串"),
    },
    {
      name: "stop_value",
      label: t("停止指令"),
      type: "text",
      optional: true,
      placeholder: "false",
    },
  ],

  clock: [
    { name: "title", label: t("标题"), type: "text", optional: true },
    {
      name: "clock_style",
      label: t("样式"),
      type: "select",
      options: [
        { value: "digital", label: t("数字") },
        { value: "analog", label: t("模拟") },
      ],
    },
    {
      name: "clock_size",
      label: t("尺寸"),
      type: "select",
      options: [
        { value: "small", label: t("小") },
        { value: "medium", label: t("中") },
        { value: "large", label: t("大") },
      ],
    },
    {
      name: "time_format",
      label: t("时间格式"),
      type: "select",
      options: [
        { value: "auto", label: t("跟随系统") },
        { value: "24", label: t("24 小时") },
        { value: "12", label: t("12 小时") },
      ],
      optional: true,
    },
    { name: "show_seconds", label: t("显示秒"), type: "boolean" },
    { name: "no_background", label: t("无背景"), type: "boolean" },
    {
      name: "time_zone",
      label: t("时区"),
      type: "text",
      optional: true,
      placeholder: "Asia/Shanghai",
      helper: t("留空则使用浏览器时区"),
    },
    {
      name: "analog_border",
      label: t("表盘边框"),
      type: "boolean",
      visible: { field: "clock_style", operator: "eq", value: "analog" },
    },
    {
      name: "analog_face_style",
      label: t("表盘数字"),
      type: "select",
      options: [
        { value: "markers", label: t("刻度") },
        { value: "numbers", label: t("阿拉伯数字") },
        { value: "roman", label: t("罗马数字") },
      ],
      visible: { field: "clock_style", operator: "eq", value: "analog" },
    },
    {
      name: "analog_ticks",
      label: t("刻度"),
      type: "select",
      options: [
        { value: "hour", label: t("小时") },
        { value: "quarter", label: t("一刻钟") },
        { value: "minute", label: t("分钟") },
        { value: "none", label: t("无") },
      ],
      visible: { field: "clock_style", operator: "eq", value: "analog" },
    },
  ],

  markdown: [
    {
      name: "style",
      label: t("样式"),
      type: "select",
      options: [
        { value: "card", label: t("卡片") },
        { value: "text-only", label: t("纯文本") },
      ],
    },
    {
      name: "title",
      label: t("标题"),
      type: "text",
      optional: true,
      visible: { field: "style", operator: "not_eq", value: "text-only" },
    },
    {
      name: "content",
      label: t("内容"),
      type: "textarea",
      helper: t("支持 Markdown 语法"),
    },
  ],

  link: [
    { name: "name", label: t("名称"), type: "text", placeholder: t("文档") },
    { name: "url", label: t("链接地址"), type: "text", placeholder: "http://127.0.0.1:8992/" },
    { name: "icon", label: t("图标"), type: "icon", optional: true, placeholder: "mdi:link-variant" },
    { name: "new_tab", label: t("新标签页打开"), type: "boolean" },
  ],

  "picture-elements": [
    { name: "title", label: t("标题"), type: "text", optional: true, placeholder: t("户型图") },
    { name: "image", label: t("底图"), type: "image" },
    { name: "elements", label: t("元素"), type: "picture_elements" },
  ],

  "path-badge": [
    { name: "title", label: t("标题"), type: "text", optional: true, placeholder: "" },
    { name: "image", label: t("底图"), type: "image", optional: true },
    {
      name: "points",
      label: t("轨迹绘制"),
      type: "path_points",
      helper: t("点击底图新增轨迹点，拖动点调整位置；值变化时只会移动徽章，轨迹本身保持不动"),
    },
    {
      name: "badges",
      label: t("轨迹徽章"),
      type: "path_badges",
    },
    {
      name: "",
      label: "",
      type: "grid",
      schema: [
        { name: "track_color", label: t("轨迹颜色"), type: "color" },
        { name: "track_width", label: t("轨迹线宽"), type: "number" },
      ],
    },
    {
      name: "",
      label: "",
      type: "grid",
      schema: [
        {
          name: "progress_min",
          label: t("范围最小值"),
          type: "number",
        },
        {
          name: "progress_max",
          label: t("范围最大值"),
          type: "number",
        },
      ],
    },
    {
      name: "",
      label: "",
      type: "grid",
      schema: [
        { name: "badge_size", label: t("徽章尺寸"), type: "number" },
        { name: "caption", label: t("说明文字"), type: "text", optional: true, placeholder: t("可选") },
      ],
    },
  ],

  line3d: [
    { name: "entity", label: t("动作"), type: "entity" },
    { name: "name", label: t("名称"), type: "text", optional: true },
    ...CHART3D_DATA_FIELDS,
    { name: "line_width", label: t("线宽"), type: "number" },
    { name: "line_color", label: t("线条颜色"), type: "color", optional: true },
    ...CHART3D_APPEARANCE_FIELDS,
    ...CHART3D_AXIS_FIELDS,
  ],

  scatter3d: [
    { name: "entity", label: t("动作"), type: "entity" },
    { name: "name", label: t("名称"), type: "text", optional: true },
    ...CHART3D_DATA_FIELDS,
    { name: "symbol_size", label: t("点大小"), type: "number" },
    { name: "point_color", label: t("点颜色"), type: "color", optional: true },
    ...CHART3D_APPEARANCE_FIELDS,
    ...CHART3D_AXIS_FIELDS,
  ],

  line2d: [
    { name: "entity", label: t("动作"), type: "entity" },
    { name: "name", label: t("名称"), type: "text", optional: true },
    ...CHART2D_DATA_FIELDS,
    { name: "line_width", label: t("线宽"), type: "number" },
    { name: "line_color", label: t("线条颜色"), type: "color", optional: true },
    ...CHART2D_APPEARANCE_FIELDS,
    ...CHART2D_AXIS_FIELDS,
  ],

  scatter2d: [
    { name: "entity", label: t("动作"), type: "entity" },
    { name: "name", label: t("名称"), type: "text", optional: true },
    ...CHART2D_DATA_FIELDS,
    { name: "symbol_size", label: t("点大小"), type: "number" },
    { name: "point_color", label: t("点颜色"), type: "color", optional: true },
    ...CHART2D_APPEARANCE_FIELDS,
    ...CHART2D_AXIS_FIELDS,
  ],

  bar: [
    { name: "name", label: t("名称"), type: "text", optional: true },
    { name: "entities", label: t("柱"), type: "bar_entities" },
    { name: "bar_color", label: t("默认柱颜色"), type: "color", optional: true, helper: t("未单独设色的柱使用此颜色") },
    ...CHART2D_APPEARANCE_FIELDS,
    ...CHART2D_AXIS_FIELDS,
  ],

  status: [
    { name: "name", label: t("名称"), type: "text", optional: true, placeholder: t("Merge-Link 连接") },
    {
      name: "",
      label: "",
      type: "grid",
      gridVariant: "appearance",
      schema: [
        { name: "icon", label: t("图标"), type: "icon", optional: true, compact: true },
        { name: "color", label: t("正常色"), type: "color", compact: true },
      ],
    },
    CONTENT_LAYOUT_FIELD,
    {
      name: "list_columns",
      label: t("状态列数"),
      type: "select",
      options: [
        { value: "1", label: t("单列") },
        { value: "2", label: t("双列") },
      ],
    },
    { name: "entities", label: t("状态项"), type: "status_entities" },
  ],
};

export function getCardConfigSchema(type: string): ConfigFieldSchema[] {
  const resolved =
    type === "button" ? "trigger" : type === "color" ? "rgba" : type;
  return CARD_CONFIG_SCHEMAS[resolved] ?? [
    { name: "entity", label: t("动作"), type: "entity", optional: true },
    { name: "name", label: t("名称"), type: "text", optional: true },
  ];
}

/** Sync grid rows/columns when content layout changes (HA tile/slider behavior). */
export function syncLayoutGridOptions(config: Record<string, unknown>): void {
  const type = config.type;
  const vertical = Boolean(config.vertical);
  const existing = { ...((config.grid_options ?? {}) as Record<string, unknown>) };

  if (type === "tile" || type === "trigger" || type === "sensor" || type === "label") {
    const rows = vertical ? 2 : 1;
    config.grid_options = {
      ...existing,
      columns: existing.columns ?? 6,
      rows,
      min_rows: rows,
      min_columns: vertical ? 3 : 6,
    };
    return;
  }

  if (type === "mic") {
    const rows = vertical ? 2 : 1;
    config.grid_options = {
      ...existing,
      columns: existing.columns ?? 6,
      rows,
      min_rows: rows,
      min_columns: vertical ? 3 : 6,
    };
    return;
  }

  if (type === "multi-fader") {
    const count = Math.max(1, Math.min(16, Math.round(Number(config.count) || 4)));
    const orientation = config.orientation === "horizontal" ? "horizontal" : "vertical";
    const rows =
      orientation === "vertical" ? 4 : Math.max(2, Math.min(8, 1 + Math.ceil(count / 2)));
    config.grid_options = {
      ...existing,
      columns: existing.columns ?? (orientation === "vertical" ? Math.min(12, Math.max(6, count * 2)) : 6),
      rows,
      // 竖向推杆至少 4 行，避免自动高度时轨道被压没
      min_rows: orientation === "vertical" ? 4 : rows,
      min_columns: vertical ? 3 : 6,
    };
    return;
  }

  if (type === "xy-pad" || type === "rgba" || type === "hsv" || type === "color") {
    const rows = type === "xy-pad" ? (vertical ? 4 : 3) : 5;
    config.grid_options = {
      ...existing,
      columns: existing.columns ?? 6,
      rows,
      min_rows: rows,
      min_columns: vertical ? 3 : 6,
    };
    return;
  }

  if (type === "slider" || type === "switch" || type === "climate" || type === "cover" || type === "gain" || type === "media") {
    const rows = vertical ? 3 : 2;
    config.grid_options = {
      ...existing,
      columns: existing.columns ?? 6,
      rows,
      min_rows: rows,
      min_columns: vertical ? 3 : 6,
    };
    return;
  }

  if (type === "status") {
    config.grid_options = {
      ...existing,
      columns: existing.columns ?? (vertical ? 3 : 6),
      rows: "auto",
      min_rows: 2,
      min_columns: vertical ? 3 : 6,
    };
  }
}

/** Convert editor values to persisted card config */
export function normalizeCardConfig(
  config: Record<string, unknown>,
  options?: { layoutChanged?: boolean },
): Record<string, unknown> {
  const next = { ...config };

  if (next.type === "button") {
    next.type = "trigger";
  }

  if (next.type === "color") {
    next.type = "rgba";
  }

  if (next.content_layout !== undefined) {
    next.vertical = next.content_layout === "vertical";
    delete next.content_layout;
  }

  if (
    options?.layoutChanged &&
    (next.type === "tile" ||
      next.type === "trigger" ||
      next.type === "sensor" ||
      next.type === "label" ||
      next.type === "mic" ||
      next.type === "slider" ||
      next.type === "switch" ||
      next.type === "climate" ||
      next.type === "cover" ||
      next.type === "gain" ||
      next.type === "media" ||
      next.type === "rgba" ||
      next.type === "hsv" ||
      next.type === "color" ||
      next.type === "xy-pad" ||
      next.type === "multi-fader" ||
      next.type === "status")
  ) {
    syncLayoutGridOptions(next);
  }

  if (next.style !== undefined) {
    if (next.style === "text-only") {
      next.text_only = true;
    } else {
      delete next.text_only;
    }
    delete next.style;
  }

  if (next.time_format === "auto") {
    delete next.time_format;
  }

  if (!next.color) {
    delete next.color;
  }

  const stripKeys = next.type === "markdown" ? ["range", ""] : ["content", "range", ""];
  for (const key of stripKeys) {
    if (key in next) delete next[key];
  }

  if (next.type === "status") {
    const cols = Number(next.list_columns);
    if (cols === 2) {
      next.list_columns = 2;
    } else {
      delete next.list_columns;
    }
  }

  if (next.type === "path-badge") {
    if (!String(next.caption ?? "").trim()) {
      delete next.caption;
    }
  }

  return next;
}

/** Convert persisted config to editor form values */
export function denormalizeCardConfig(config: Record<string, unknown>): Record<string, unknown> {
  const next = { ...config };

  if ("vertical" in next) {
    next.content_layout = next.vertical ? "vertical" : "horizontal";
  } else if (
    next.type === "tile" ||
    next.type === "trigger" ||
    next.type === "mic" ||
    next.type === "slider" ||
    next.type === "switch" ||
    next.type === "climate" ||
    next.type === "cover" ||
    next.type === "gain" ||
    next.type === "media" ||
    next.type === "status"
  ) {
    next.content_layout = "horizontal";
  }

  if (next.text_only) {
    next.style = "text-only";
  } else if (next.type === "markdown") {
    next.style = "card";
  }

  if (next.type === "clock" && !next.time_format) {
    next.time_format = "auto";
  }

  if (next.type === "climate") {
    if (next.min === undefined) next.min = 0;
    if (next.max === undefined) next.max = 100;
    if (next.step === undefined) next.step = 1;
  }

  if (next.type === "gain") {
    if (next.min === undefined) next.min = -60;
    if (next.max === undefined) next.max = 12;
    if (next.step === undefined) next.step = 1;
  }

  if (next.type === "cover" && next.position_count === undefined) {
    next.position_count = 4;
  }

  if (next.type === "clock") {
    if (!next.clock_style) next.clock_style = "digital";
    if (!next.clock_size) next.clock_size = "small";
  }

  if (next.type === "clock" && next.analog_border === undefined && next.clock_style === "analog") {
    next.analog_border = true;
  }

  if (next.type === "clock" && !next.analog_face_style && next.clock_style === "analog") {
    next.analog_face_style = "markers";
  }

  if (next.type === "heading") {
    if (!next.heading_style) next.heading_style = "title";
    if (!next.heading) next.heading = t("新建部件");
    if (!next.badges) next.badges = [];
  }

  if (!next.elements && next.type === "picture-elements") {
    next.elements = [];
  }

  if (next.type === "path-badge") {
    if (!next.image) next.image = "";
    if (next.progress_min === undefined) next.progress_min = 0;
    if (next.progress_max === undefined) next.progress_max = 1;
    if (
      (!Array.isArray(next.points) || next.points.length === 0) &&
      !String(next.path ?? "").trim()
    ) {
      next.points = DEFAULT_PATH_BADGE_POINTS.map((point) => ({ ...point }));
    }
    if (!Array.isArray(next.badges) || next.badges.length === 0) {
      const legacyEntity = String(next.entity ?? "").trim();
      if (legacyEntity) {
        next.badges = [
          {
            type: "entity",
            entity: legacyEntity,
            name: String(next.name ?? "").trim() || undefined,
            icon: String(next.icon ?? "").trim() || undefined,
            color: String(next.badge_color ?? "").trim() || undefined,
            show_icon: true,
            show_name: Boolean(next.show_state),
            show_state: Boolean(next.show_state),
            attribute: String(next.attribute ?? "").trim() || undefined,
          },
        ];
      } else {
        next.badges = DEFAULT_PATH_ELEMENT_BADGES.map((badge) => ({ ...badge }));
      }
    }
  }

  if (next.type === "line3d") {
    if (next.max_points === undefined) next.max_points = CHART3D_DEFAULTS.max_points;
    if (next.line_width === undefined) next.line_width = CHART3D_DEFAULTS.line_width;
    if (next.show_axes === undefined) next.show_axes = CHART3D_DEFAULTS.show_axes;
    if (next.auto_rotate === undefined) next.auto_rotate = CHART3D_DEFAULTS.auto_rotate;
  }

  if (next.type === "scatter3d") {
    if (next.max_points === undefined) next.max_points = CHART3D_DEFAULTS.max_points;
    if (next.symbol_size === undefined) next.symbol_size = CHART3D_DEFAULTS.symbol_size;
    if (next.show_axes === undefined) next.show_axes = CHART3D_DEFAULTS.show_axes;
    if (next.auto_rotate === undefined) next.auto_rotate = CHART3D_DEFAULTS.auto_rotate;
  }

  if (next.type === "line2d") {
    if (next.max_points === undefined) next.max_points = CHART2D_DEFAULTS.max_points;
    if (next.line_width === undefined) next.line_width = CHART2D_DEFAULTS.line_width;
    if (next.show_axes === undefined) next.show_axes = CHART2D_DEFAULTS.show_axes;
    if (next.show_grid === undefined) next.show_grid = CHART2D_DEFAULTS.show_grid;
  }

  if (next.type === "scatter2d") {
    if (next.max_points === undefined) next.max_points = CHART2D_DEFAULTS.max_points;
    if (next.symbol_size === undefined) next.symbol_size = CHART2D_DEFAULTS.symbol_size;
    if (next.show_axes === undefined) next.show_axes = CHART2D_DEFAULTS.show_axes;
    if (next.show_grid === undefined) next.show_grid = CHART2D_DEFAULTS.show_grid;
  }

  if (next.type === "bar") {
    if (!next.entities) next.entities = [];
    if (next.show_axes === undefined) next.show_axes = CHART2D_DEFAULTS.show_axes;
    if (next.show_grid === undefined) next.show_grid = CHART2D_DEFAULTS.show_grid;
  }

  if (next.type === "status") {
    if (!next.entities) next.entities = [];
    if (!next.icon) next.icon = "mdi:lan-connect";
    next.list_columns = Number(next.list_columns) === 2 ? "2" : "1";
  }

  if (next.type === "xy-pad") {
    if (next.show_grid === undefined) next.show_grid = XY_PAD_DEFAULTS.show_grid;
    if (next.snap_center === undefined) next.snap_center = XY_PAD_DEFAULTS.snap_center;
    if (next.invert_y === undefined) next.invert_y = XY_PAD_DEFAULTS.invert_y;
    if (next.x_min === undefined) next.x_min = XY_PAD_DEFAULTS.x_min;
    if (next.x_max === undefined) next.x_max = XY_PAD_DEFAULTS.x_max;
    if (next.y_min === undefined) next.y_min = XY_PAD_DEFAULTS.y_min;
    if (next.y_max === undefined) next.y_max = XY_PAD_DEFAULTS.y_max;
    if (next.step === undefined) next.step = XY_PAD_DEFAULTS.step;
  }

  if (next.type === "link") {
    if (next.new_tab === undefined) next.new_tab = true;
    if (!next.url) next.url = "http://127.0.0.1:8992/";
  }

  return next;
}
