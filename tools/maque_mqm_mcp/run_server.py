#!/usr/bin/env python3
"""Entry point for the maque_mqm_mcp stdio server.

Usage:
    python tools/maque_mqm_mcp/run_server.py

MCP client configuration (stdio):
    command: <python executable>
    args:    ["D:/Github/maque/tools/maque_mqm_mcp/run_server.py"]
    cwd:     D:/Github/maque
"""
from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from mqm_mcp.server import main  # noqa: E402

if __name__ == "__main__":
    main()
