"""检查启动器实际使用的项目环境，不启动业务或读取用户数据。"""
import importlib
from pathlib import Path
import sys

environment = Path(sys.argv[2]).resolve()
entry = Path(sys.argv[3]).resolve()
if sys.prefix == sys.base_prefix or Path(sys.prefix).resolve() != environment:
    raise RuntimeError("启动器未使用本项目虚拟环境")
sys.path.insert(0, str(environment.parent))
for module in filter(None, sys.argv[1].split(",")):
    importlib.import_module(module)
compile(entry.read_text(encoding="utf-8-sig"), str(entry), "exec")
print("开发环境检查通过：Python " + sys.version.split()[0])
