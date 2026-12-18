"""Project-relative paths for the resolver verification scripts.

These scripts read the editor's log, read the probe's tracked export, and write fixture folders under the project's
Saved/ directory, all of which sit at a fixed offset from this file (Scripts/ResolverVerification/ -> project root).
Deriving them here rather than hardcoding an absolute path in each script keeps the harness runnable from any clone.

PROBE_EXPORT is the one version-controlled input: QL_SplitProbe's own export, kept beside these scripts as the probe's
definition. Everything else here is gitignored: the fixtures are REGENERATED from PROBE_EXPORT by the make_*.py scripts,
and the log is whatever the last editor session produced.
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.abspath(os.path.join(HERE, "..", ".."))

PROBE_EXPORT = os.path.join(HERE, "QL_SplitProbe")
EXPORT_ROOT = os.path.join(PROJECT, "Saved", "QuestExport")
LOG = os.path.join(PROJECT, "Saved", "Logs", "SimpleQuestDemo.log")

