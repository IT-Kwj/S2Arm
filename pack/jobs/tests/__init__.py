"""pack/jobs 出包单测：本目录本身进 sys.path，兄弟测试模块（test_oneclick_lines 等）两种跑法都能导入。
门禁按 unittest discover -s pack/jobs/tests 跑，起点目录自带进 sys.path；在 pack/jobs 下按模块名单跑（python3 -m unittest tests.test_android_export）
原先不带，test_android_export 等 5 项报「No module named test_oneclick_lines」——门禁绿、单跑红。包初始化在这里补上，单跑与门禁同一套导入。"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)
