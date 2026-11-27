"""Loading records and the manifest. Read-only: nothing here writes to results/raw."""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
RESULTS_DIR = REPO_ROOT / "results"


class RecordError(Exception):
    pass


@dataclass(frozen=True)
class ManifestEntry:
    line_no: int
    run_id: str
    tool: str
    experiment: str
    file: str
    bytes: int
    sha256: str
    git_commit: str
    git_dirty: bool
    utc_written: str

    def path(self, results_dir: Path = RESULTS_DIR) -> Path:
        return results_dir / self.file


def read_manifest(results_dir: Path = RESULTS_DIR) -> list[ManifestEntry]:
    path = results_dir / "manifest.jsonl"
    if not path.exists():
        return []
    entries = []
    with path.open(encoding="utf-8") as f:
        for i, line in enumerate(f, start=1):
            if not line.strip():
                continue
            try:
                d = json.loads(line)
                entries.append(ManifestEntry(line_no=i, **d))
            except (json.JSONDecodeError, TypeError) as e:
                raise RecordError(f"{path}:{i}: bad manifest line: {e}") from e
    return entries


def load_record(path: Path, schema_prefix: str | None = None) -> dict:
    """Load one record. If schema_prefix is given (e.g. 'phase0.e2.'), check it."""
    with Path(path).open(encoding="utf-8") as f:
        rec = json.load(f)
    schema = rec.get("schema", "")
    if not schema.startswith("phase0."):
        raise RecordError(f"{path}: not a phase0 record (schema={schema!r})")
    if schema_prefix is not None and not schema.startswith(schema_prefix):
        raise RecordError(f"{path}: expected schema {schema_prefix}*, got {schema!r}")
    return rec


def percentiles(samples) -> dict:
    """Same definition as libs/common stats: numpy linear quantiles, median = 50th percentile.

    Do not use np.median: it averages the two middle values and can differ from the
    C++ summary in the last bit.
    """
    import numpy as np

    a = np.asarray(samples, dtype=float)
    q1, med, q3, p99 = np.percentile(a, [25, 50, 75, 99], method="linear")
    return {
        "n": int(a.size),
        "min": float(a.min()),
        "q1": float(q1),
        "median": float(med),
        "q3": float(q3),
        "iqr": float(q3 - q1),
        "p99": float(p99),
        "max": float(a.max()),
    }
