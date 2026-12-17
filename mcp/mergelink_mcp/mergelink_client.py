# -*- coding: utf-8 -*-
"""MergeLink HTTP 客户端：封装 MergeLink / MergeLink Runtime 的 8992 端口 HTTP API。

仅用标准库（urllib），零第三方依赖。
"""

from __future__ import annotations

import json
import os
import urllib.error
import urllib.request
from typing import Any, Optional


class MergeLinkError(Exception):
    """MergeLink API 调用失败。"""


class MergeLinkClient:
    """与 MergeLink（GUI）或 MergeLink Runtime（Headless）的 HTTP 服务通信。"""

    def __init__(
        self,
        host: Optional[str] = None,
        port: Optional[int] = None,
        timeout: float = 30.0,
    ) -> None:
        # 环境变量：优先 MERGELINK_*，兼容旧名 FLOW_*
        self.host = host or os.environ.get("MERGELINK_HOST") or os.environ.get("FLOW_HOST", "127.0.0.1")
        self.port = int(port or os.environ.get("MERGELINK_PORT") or os.environ.get("FLOW_PORT", "8992"))
        self.timeout = timeout
        self.base = f"http://{self.host}:{self.port}"
        # 关键：禁用系统代理，确保对 127.0.0.1 的请求不被代理软件劫持（否则返回 502）
        self._opener = urllib.request.build_opener(
            urllib.request.ProxyHandler({}),
        )

    # ------------------------------------------------------------------
    def _request(
        self,
        method: str,
        path: str,
        data: Optional[bytes] = None,
        content_type: str = "application/json; charset=utf-8",
    ) -> tuple[int, bytes]:
        req = urllib.request.Request(
            self.base + path,
            data=data,
            method=method,
            headers={"Content-Type": content_type}
            if data is not None
            else {},
        )
        try:
            with self._opener.open(req, timeout=self.timeout) as resp:
                return resp.status, resp.read()
        except urllib.error.HTTPError as exc:  # 4xx/5xx 也带回包体
            return exc.code, exc.read()
        except urllib.error.URLError as exc:
            raise MergeLinkError(
                f"无法连接 MergeLink ({self.base})：{exc.reason}。"
                "请确认 MergeLink / MergeLink Runtime 正在运行，或用环境变量 MERGELINK_HOST/MERGELINK_PORT 指定地址。"
            ) from exc

    @staticmethod
    def _decode(body: bytes) -> Any:
        try:
            return json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            return body.decode("utf-8", errors="replace")

    # ------------------------------------------------------------------
    def get_app_info(self) -> dict:
        """GET /api/info/app — 软件名与版本（兼探活）。"""
        status, body = self._request("GET", "/api/info/app")
        if status != 200:
            raise MergeLinkError(f"/api/info/app 返回 {status}")
        return json.loads(body.decode("utf-8"))

    def get_current_project_info(self) -> dict:
        """GET /api/info/current_flow — 当前工程元信息（可能 ok=false）。"""
        status, body = self._request("GET", "/api/info/current_flow")
        return json.loads(body.decode("utf-8"))

    def download_current_project(self) -> Optional[bytes]:
        """GET /api/download/current_flow — 下载当前工程 .flow 字节。

        无工程 / 文件不存在时返回 None。
        """
        status, body = self._request("GET", "/api/download/current_flow")
        if status == 404:
            return None
        if status != 200:
            raise MergeLinkError(f"下载当前工程失败：HTTP {status}")
        return body

    def upload_project(self, filename: str, data: bytes) -> dict:
        """POST /api/upload/flow?filename=… — 上传 .flow 并触发加载。

        成功后 MergeLink 主窗口就地加载该工程（flowFileUploaded → loadFileFromPath）。
        """
        from urllib.parse import quote

        path = f"/api/upload/flow?filename={quote(filename)}"
        status, body = self._request(
            "POST", path, data=data, content_type="application/octet-stream"
        )
        result = json.loads(body.decode("utf-8"))
        if status != 200 or not result.get("ok"):
            raise MergeLinkError(f"上传失败：HTTP {status} {result}")
        return result

    # ------------------------------------------------------------------
    # REST v1 增量图编辑（/api/v1/graph）—— 节点 ID 稳定，无需整图重传
    # ------------------------------------------------------------------
    def _graph_request(self, method: str, path: str, payload: Optional[dict] = None) -> dict:
        """通用图 API 请求：4xx/5xx 时抛 MergeLinkError（带服务端 error 字段）。"""
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8") if payload is not None else None
        status, body = self._request(method, path, data=data)
        try:
            result = json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            result = {"ok": False, "error": body.decode("utf-8", errors="replace")}
        if status >= 400 or not result.get("ok"):
            raise MergeLinkError(
                f"{method} {path} 失败：{result.get('error', status)}"
                + (f"（{result.get('detail', '')}）" if result.get("detail") else "")
                + (f" 可用端口数 out={result.get('out_ports')} in={result.get('in_ports')}" if result.get("out_ports") is not None else "")
            )
        return result

    def graph_get(self) -> dict:
        """GET /api/v1/graph — 读取当前图（导航栈当前层，与界面实时一致）。"""
        return self._graph_request("GET", "/api/v1/graph")

    def graph_add_node(self, node_type: str, x: Optional[float] = None, y: Optional[float] = None) -> dict:
        """POST /api/v1/graph/nodes — 创建节点，返回 {"ok":true,"node_id":N,"node":{...}}。"""
        payload: dict = {"type": node_type}
        if x is not None or y is not None:
            payload["position"] = {"x": float(x or 0), "y": float(y or 0)}
        return self._graph_request("POST", "/api/v1/graph/nodes", payload)

    def graph_patch_node(
        self,
        node_id: int,
        internal_data: Optional[dict] = None,
        position: Optional[dict] = None,
        remarks: Optional[str] = None,
        muted: Optional[bool] = None,
    ) -> dict:
        """PATCH /api/v1/graph/nodes/{id} — 增量修改节点属性/位置。"""
        body: dict = {}
        if internal_data is not None:
            body["internal-data"] = internal_data
        if position is not None:
            body["position"] = position
        if remarks is not None:
            body["remarks"] = remarks
        if muted is not None:
            body["muted"] = bool(muted)
        return self._graph_request("PATCH", f"/api/v1/graph/nodes/{int(node_id)}", body)

    def graph_delete_node(self, node_id: int) -> dict:
        """DELETE /api/v1/graph/nodes/{id} — 删除节点（自动断开其连线）。"""
        return self._graph_request("DELETE", f"/api/v1/graph/nodes/{int(node_id)}")

    def graph_connect(self, out_node: int, out_port: int, in_node: int, in_port: int) -> dict:
        """POST /api/v1/graph/connections — 建立连线。"""
        return self._graph_request(
            "POST",
            "/api/v1/graph/connections",
            {
                "out_node": int(out_node),
                "out_port": int(out_port),
                "in_node": int(in_node),
                "in_port": int(in_port),
            },
        )

    def graph_disconnect(self, out_node: int, out_port: int, in_node: int, in_port: int) -> dict:
        """DELETE /api/v1/graph/connections/... — 删除连线。"""
        path = (
            f"/api/v1/graph/connections/{int(out_node)}/{int(out_port)}"
            f"/{int(in_node)}/{int(in_port)}"
        )
        return self._graph_request("DELETE", path)

    # ------------------------------------------------------------------
    # REST v1 计划任务（/api/v1/tasks）
    # ------------------------------------------------------------------
    def tasks_list(self) -> dict:
        """GET /api/v1/tasks — 列出全部计划任务。"""
        return self._graph_request("GET", "/api/v1/tasks")

    def tasks_add(
        self,
        address: str,
        host: str = "127.0.0.1",
        port: int = 6001,
        value: str = "",
        osc_type: str = "String",
        schedule_type: str = "once",
        time: str = "",
        conditions: Optional[list] = None,
        remarks: str = "",
    ) -> dict:
        """POST /api/v1/tasks — 新建计划任务，返回 {"ok":true,"index":N}。"""
        body: dict = {
            "address": address,
            "host": host,
            "port": int(port),
            "osc_type": osc_type,
            "value": value,
            "schedule_type": schedule_type,
            "remarks": remarks,
        }
        if time:
            body["time"] = time
        if conditions:
            body["conditions"] = conditions
        return self._graph_request("POST", "/api/v1/tasks", body)

    def tasks_update(self, index: int, patch: dict) -> dict:
        """PATCH /api/v1/tasks/{index} — 部分更新任务（仅覆盖携带字段）。"""
        return self._graph_request("PATCH", f"/api/v1/tasks/{int(index)}", patch)

    def tasks_delete(self, index: int) -> dict:
        """DELETE /api/v1/tasks/{index} — 删除任务。"""
        return self._graph_request("DELETE", f"/api/v1/tasks/{int(index)}")

    def send_command(self, address: str, value: Any) -> dict:
        """POST /api/command — 发送控制指令（OSC 地址树）。"""
        payload = json.dumps({"address": address, "value": value}).encode("utf-8")
        status, body = self._request("POST", "/api/command", data=payload)
        result = json.loads(body.decode("utf-8"))
        if status != 200 or not result.get("ok"):
            raise MergeLinkError(f"指令被拒绝：HTTP {status} {result}")
        return result
