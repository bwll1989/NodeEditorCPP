import { css, html, LitElement, nothing } from "lit";
import { customElement, state } from "lit/decorators.js";
import { actionDisplayName, createAction } from "../../../data/actions";
import { t, tf } from "../../../common/i18n/i18n";

@customElement("flow-manual-action-form")
export class FlowManualActionForm extends LitElement {
  @state() private _entity = "";

  @state() private _name = "";

  @state() private _error = "";

  @state() private _adding = false;

  @state() private _success = "";

  /** 学习模式：捕获下一条 WS 推送的地址自动填入控制地址框 */
  @state() private _learning = false;

  private _learnHandler: ((ev: Event) => void) | null = null;

  private _learnTimer: ReturnType<typeof setTimeout> | null = null;

  disconnectedCallback(): void {
    super.disconnectedCallback();
    this._stopLearning();
  }

  private _reset(): void {
    this._entity = "";
    this._name = "";
    this._error = "";
  }

  /** 进入/退出学习模式：监听下一条 flow-ws-message，取其地址填入（10s 超时自动取消） */
  private _toggleLearning(): void {
    if (this._learning) {
      this._stopLearning();
      this._error = "";
      return;
    }
    this._learning = true;
    this._error = "";
    this._success = "";
    this._learnHandler = (ev: Event) => {
      const detail = (ev as CustomEvent<{ address?: string }>).detail;
      const address = String(detail?.address ?? "").trim();
      if (!address) return;
      this._entity = address;
      this._stopLearning();
      this._success = t("已捕获地址，请核对后点击添加。");
    };
    document.addEventListener("flow-ws-message", this._learnHandler as EventListener);
    this._learnTimer = setTimeout(() => {
      this._stopLearning();
      this._error = t("10 秒内未捕获地址，请确认已连接主程序，并去主程序操作目标节点。");
    }, 10000);
  }

  private _stopLearning(): void {
    if (this._learnHandler) {
      document.removeEventListener("flow-ws-message", this._learnHandler as EventListener);
      this._learnHandler = null;
    }
    if (this._learnTimer) {
      clearTimeout(this._learnTimer);
      this._learnTimer = null;
    }
    this._learning = false;
  }

  private async _submit(): Promise<void> {
    const entity = this._entity.trim();
    if (!entity) {
      this._error = t("请输入控制地址");
      return;
    }
    if (!entity.startsWith("/")) {
      this._error = t("控制地址应以 / 开头");
      return;
    }

    this._adding = true;
    this._error = "";
    this._success = "";
    const name = this._name.trim() || entity;
    const item = await createAction(entity, name);
    this._adding = false;
    if (!item) {
      this._error = t("添加失败，请检查地址是否有效");
      return;
    }

    this._success = tf("已添加：%1", actionDisplayName(item));
    this._reset();
  }

  protected render() {
    return html`
      <p class="help">${t("无节点右键导出时，可在此手动登记控制地址。")}</p>
      <div class="form">
        <label class="field">
          <span class="label">${t("控制地址")}</span>
          <input
            type="text"
            .value=${this._entity}
            placeholder="/dataflow/0/mix"
            ?disabled=${this._adding}
            @input=${(ev: Event) => {
              this._entity = (ev.target as HTMLInputElement).value;
              this._error = "";
              this._success = "";
            }}
          />
        </label>
        <label class="field">
          <span class="label">${t("显示名称")}</span>
          <input
            type="text"
            .value=${this._name}
            placeholder=${t("留空则用地址")}
            ?disabled=${this._adding}
            @input=${(ev: Event) => {
              this._name = (ev.target as HTMLInputElement).value;
            }}
          />
        </label>
        <div class="actions">
          <button
            type="button"
            class="btn learn ${this._learning ? "active" : ""}"
            ?disabled=${this._adding}
            title=${this._learning
              ? t("正在监听主程序推送，再次点击停止")
              : t("点击后到主程序操作目标节点，下一条推送地址自动填入")}
            @click=${() => this._toggleLearning()}
          >
            ${this._learning ? t("监听中…") : t("学习")}
          </button>
          <button
            type="button"
            class="btn primary"
            ?disabled=${this._adding}
            @click=${() => void this._submit()}
          >
            ${this._adding ? t("添加中…") : t("添加")}
          </button>
        </div>
      </div>
      ${this._learning
        ? html`<p class="listening">${t("正在监听主程序推送，请到主程序操作目标节点（10 秒超时）。")}</p>`
        : nothing}
      ${this._error ? html`<p class="error">${this._error}</p>` : nothing}
      ${this._success ? html`<p class="success">${this._success}</p>` : nothing}
    `;
  }

  static styles = css`
    :host {
      display: block;
    }
    .help {
      margin: 0 0 8px;
      font-size: 12px;
      line-height: 1.4;
      color: var(--secondary-text-color);
    }
    .form {
      display: grid;
      grid-template-columns: minmax(0, 1.3fr) minmax(0, 1fr) auto;
      gap: 8px;
      align-items: end;
    }
    .field {
      display: flex;
      flex-direction: column;
      gap: 4px;
      min-width: 0;
    }
    .label {
      font-size: 12px;
      color: var(--secondary-text-color);
    }
    input {
      width: 100%;
      box-sizing: border-box;
      height: 32px;
      font: inherit;
      font-size: 13px;
      border: 1px solid var(--divider-color);
      border-radius: 8px;
      padding: 0 8px;
      color: var(--primary-text-color);
      background: var(--card-background-color, #fff);
    }
    .error,
    .success {
      margin: 6px 0 0;
      font-size: 12px;
    }
    .error {
      color: var(--error-color, #db4437);
    }
    .success {
      color: var(--success-color, #0f9d58);
    }
    .hint-learning {
      margin: 6px 0 0;
      font-size: 12px;
      color: var(--primary-color);
    }
    .actions {
      display: flex;
      align-items: flex-end;
      gap: 6px;
    }
    .btn {
      border: 1px solid var(--divider-color);
      border-radius: 8px;
      background: var(--card-background-color, #fff);
      color: var(--primary-text-color);
      font: inherit;
      font-size: 13px;
      font-weight: 600;
      height: 32px;
      padding: 0 12px;
      cursor: pointer;
      white-space: nowrap;
    }
    .btn.primary {
      border-color: var(--primary-color);
      background: var(--primary-color);
      color: #fff;
    }
    .btn.learn {
      color: var(--primary-color);
      border-color: var(--primary-color);
      background: var(--card-background-color, #fff);
    }
    .btn.learn.active {
      background: var(--primary-color);
      color: #fff;
      animation: learn-pulse 1.2s ease-in-out infinite;
    }
    .btn:disabled {
      opacity: 0.6;
      cursor: not-allowed;
    }
    @keyframes pulse {
      0%,
      100% {
        opacity: 1;
      }
      50% {
        opacity: 0.55;
      }
    }
    .btn.learn.active {
      animation: pulse 1.2s ease-in-out infinite;
    }
    @media (max-width: 520px) {
      .form {
        grid-template-columns: 1fr;
      }
      .actions {
        justify-content: flex-start;
      }
    }
  `;
}

declare global {
  interface HTMLElementTagNameMap {
    "flow-manual-action-form": FlowManualActionForm;
  }
}
