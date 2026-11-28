import { css, html, LitElement } from "lit";
import { customElement, property } from "lit/decorators.js";
import type { EntityPickerValueChangedDetail } from "../../../components/ha-entity-picker";
import type { LovelaceBarEntityConfig } from "../../../types";
import { t } from "../../../common/i18n/i18n";
import "../../../components/ha-entity-picker";
import "../../../components/ha-color-picker";

@customElement("flow-bar-entities-editor")
export class FlowBarEntitiesEditor extends LitElement {
  @property({ attribute: false }) public entities: LovelaceBarEntityConfig[] = [];

  private _emit(entities: LovelaceBarEntityConfig[]): void {
    this.dispatchEvent(
      new CustomEvent("entities-changed", {
        bubbles: true,
        composed: true,
        detail: { entities },
      }),
    );
  }

  private _add(): void {
    this._emit([...this.entities, { entity: "", name: "" }]);
  }

  private _remove(index: number): void {
    this._emit(this.entities.filter((_, i) => i !== index));
  }

  private _patch(index: number, patch: Partial<LovelaceBarEntityConfig>): void {
    this._emit(this.entities.map((item, i) => (i === index ? { ...item, ...patch } : item)));
  }

  protected render() {
    return html`
      <div class="editor">
        <div class="head">
          <span class="label">${t("柱（每柱绑定一个动作）")}</span>
          <button type="button" class="add" @click=${this._add}>${t("+ 添加柱")}</button>
        </div>
        ${this.entities.length === 0
          ? html`<p class="empty">${t("添加动作后，每根柱显示对应动作的实时数值")}</p>`
          : this.entities.map(
              (item, index) => html`
                <div class="row">
                  <span class="index">${index + 1}</span>
                  <ha-entity-picker
                    compact
                    label=""
                    placeholder=${t("动作")}
                    .value=${item.entity ?? ""}
                    @value-changed=${(ev: CustomEvent<EntityPickerValueChangedDetail>) => {
                      ev.stopPropagation();
                      this._patch(index, {
                        entity: ev.detail.value,
                        ...(ev.detail.actionName ? { name: ev.detail.actionName } : {}),
                      });
                    }}
                  ></ha-entity-picker>
                  <input
                    class="name"
                    type="text"
                    .value=${item.name ?? ""}
                    placeholder=${t("名称")}
                    @input=${(ev: Event) =>
                      this._patch(index, { name: (ev.target as HTMLInputElement).value })}
                  />
                  <ha-color-picker
                    compact
                    hideHelper
                    label=${t("颜色")}
                    .value=${item.color ?? ""}
                    @color-changed=${(ev: CustomEvent<{ value: string }>) => {
                      ev.stopPropagation();
                      this._patch(index, { color: ev.detail.value });
                    }}
                  ></ha-color-picker>
                  <button
                    type="button"
                    class="remove"
                    aria-label=${t("删除")}
                    title=${t("删除")}
                    @click=${() => this._remove(index)}
                  >
                    ×
                  </button>
                </div>
              `,
            )}
      </div>
    `;
  }

  static styles = css`
    .editor {
      margin-bottom: 12px;
    }
    .head {
      display: flex;
      align-items: center;
      justify-content: space-between;
      gap: 8px;
      margin-bottom: 8px;
    }
    .label {
      font-size: 13px;
      font-weight: 600;
      color: var(--primary-text-color);
    }
    .add {
      border: none;
      background: transparent;
      color: var(--primary-color, #79ae31);
      font-size: 13px;
      font-weight: 600;
      cursor: pointer;
      padding: 0;
    }
    .empty {
      margin: 0 0 8px;
      font-size: 12px;
      color: var(--secondary-text-color);
      line-height: 1.4;
    }
    .row {
      display: flex;
      align-items: center;
      gap: 8px;
      padding: 6px 0;
      border-top: 1px solid var(--divider-color);
    }
    .index {
      flex: 0 0 20px;
      font-size: 12px;
      color: var(--secondary-text-color);
      text-align: center;
    }
    .row ha-entity-picker {
      flex: 1 1 45%;
      min-width: 96px;
    }
    .name {
      flex: 0 1 88px;
      min-width: 64px;
      box-sizing: border-box;
      height: 36px;
      font: inherit;
      font-size: 13px;
      border: 1px solid var(--divider-color);
      border-radius: 8px;
      padding: 0 10px;
      color: var(--primary-text-color);
      background: var(--card-background-color, #fff);
    }
    .row ha-color-picker {
      flex: 0 1 108px;
      min-width: 80px;
    }
    .remove {
      flex: 0 0 28px;
      width: 28px;
      height: 28px;
      border: none;
      border-radius: 6px;
      background: transparent;
      color: var(--secondary-text-color);
      font-size: 20px;
      line-height: 1;
      cursor: pointer;
      padding: 0;
    }
    .remove:hover {
      color: var(--error-color, #db4437);
      background: rgba(219, 68, 55, 0.08);
    }
    @media (max-width: 520px) {
      .row {
        flex-wrap: wrap;
      }
      .row ha-entity-picker {
        flex: 1 1 100%;
      }
    }
  `;
}

declare global {
  interface HTMLElementTagNameMap {
    "flow-bar-entities-editor": FlowBarEntitiesEditor;
  }
}
