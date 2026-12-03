"""Delta interval columns as Unity Catalog reports them, against the Spark-written fixture in data/interval.

Spark has two interval kinds, year-month and day-time, and duckdb-delta reads them as INTERVAL_YEAR_MONTH and
INTERVAL_DAY_TIME: INTERVAL under an alias that keeps the kinds apart. The catalog's type text and type JSON map
to the same two types, so a listing types the columns as a read of the log does. Only that read decodes the
stored INT32 months and INT64 micros, so a table with an interval column always reads its log: under a
scan-plan attach too, whichever of type_text and type_json names the interval, and a read off the reported
schema alone is refused (test_schema_handling.py).

The fixture is a copy of duckdb-delta's data/inlined/interval/spark_interval (Spark 4.2, delta-spark 4.4.1);
the rows below are its test/sql/inlined/interval/read.test rows. The mock is the only catalog these tests
can use: OSS Unity Catalog refuses to register an interval column (with `type_json`: "Unsupported Delta
primitive type"; without: "null/empty typeJson"), so only Databricks reports one.
"""

from pathlib import Path

import pytest

from uc import delta_log_columns
from uc.mock import MockUnityCatalog, delta_table, run

_REPO = Path(__file__).resolve().parents[2]
_FIXTURE = _REPO / "data" / "interval"


def _columns(location, with_json=True):
    """The columns UC reports for the fixture, read off its Delta schema; with_json=False sends type text only."""
    columns = []
    for position, (name, text, type_name, js) in enumerate(delta_log_columns(location)):
        column = {"name": name, "type_text": text, "type_name": type_name, "position": position, "nullable": True}
        if with_json:
            column["type_json"] = js
        columns.append(column)
    return columns


def _catalog(location, columns=None, plan=None):
    columns = _columns(_FIXTURE) if columns is None else columns
    return MockUnityCatalog([delta_table("intervals", location, columns)], plan=plan)


def _rows(stdout):
    return [line for line in stdout.splitlines() if "|" in line]


LISTED = "SELECT column_types FROM (SHOW ALL TABLES) WHERE name = 'intervals';"
LISTED_ROW = (
    "[INTEGER, INTERVAL_YEAR_MONTH, INTERVAL_DAY_TIME, INTERVAL_YEAR_MONTH, INTERVAL_DAY_TIME, "
    "'STRUCT(n INTERVAL_YEAR_MONTH, gap INTERVAL_DAY_TIME)', 'INTERVAL_YEAR_MONTH[]', "
    "'MAP(VARCHAR, INTERVAL_DAY_TIME)']"
)

# Every column, both range ends and NULLs: year-month values are months only, day-time values micros only
READ = "SELECT id, ym, dt, y, h, s.n, s.gap, l, m FROM unity.plain.intervals{at} ORDER BY id;"
READ_ROWS = [
    "1|1 year 2 months|76:05:06.789123|2 years|25:00:00|1 month|24:00:00|[1 month, -2 months, NULL]|{a='36:00:00'}",
    "2|-1 month|-00:00:00.000001|-1 year|-01:00:00|-1 year|NULL|[]|{b='-24:00:00'}",
    "3|NULL|NULL|NULL|NULL|NULL|NULL|NULL|NULL",
    "4|00:00:00|24:00:00|00:00:00|24:00:00|00:00:00|24:00:00|[1 year]|{}",
    "5|178956970 years 7 months|2562047788:00:54.775807|NULL|NULL|NULL|NULL|NULL|NULL",
    "6|-178956970 years -8 months|-2562047788:00:54.775808|NULL|NULL|NULL|NULL|NULL|NULL",
]


def _plan_for(location):
    files = sorted(str(p) for p in location.glob("*.parquet"))

    def plan(path):
        tasks = [{"data-file": {"content": "data", "file-path": f, "file-format": "parquet"}} for f in files]
        return {"status": "completed", "plan-id": "p1", "file-scan-tasks": tasks}

    return plan


# -----------------------------------------------------------------------------
# Listing: both spellings of the type
#


@pytest.mark.parametrize("with_json", [True, False], ids=["type_json", "type_text"])
def test_intervals_list_as_their_kind(with_json, tmp_path):
    """The listing answers from the report alone, here with no log behind it."""
    with _catalog(tmp_path, _columns(_FIXTURE, with_json)) as mock:
        result, stdout = run(mock, LISTED)

    assert result.returncode == 0, stdout + result.stderr
    assert LISTED_ROW in stdout, stdout + result.stderr


# -----------------------------------------------------------------------------
# Reads go through the log
#


@pytest.mark.parametrize("with_json", [True, False], ids=["type_json", "type_text"])
def test_intervals_read_through_the_log(with_json):
    """The report types every column as the log does, so the read binds with no divergence warning."""
    with _catalog(_FIXTURE, _columns(_FIXTURE, with_json)) as mock:
        result, stdout = run(mock, LISTED + READ.format(at=""))

    combined = stdout + result.stderr
    assert result.returncode == 0, combined
    assert LISTED_ROW in stdout, combined
    assert _rows(stdout) == READ_ROWS, combined
    assert "schema.Resolve" not in stdout, combined


def test_intervals_read_at_a_version():
    with _catalog(_FIXTURE) as mock:
        result, stdout = run(
            mock,
            READ.format(at=" AT (VERSION => 1)")
            + "SELECT count(*), 'rows' FROM unity.plain.intervals AT (VERSION => 0);",
        )

    combined = stdout + result.stderr
    assert result.returncode == 0, combined
    assert _rows(stdout) == READ_ROWS + ["0|rows"], combined


@pytest.mark.parametrize(
    "sql,message",
    [
        (
            "SELECT id FROM unity.plain.intervals WHERE ym = INTERVAL '30 days';",
            "a Delta year-month interval holds whole months only",
        ),
        ("SELECT ym + dt FROM unity.plain.intervals;", "Delta keeps year-month and day-time intervals apart"),
    ],
    ids=["value_of_the_other_kind", "kinds_combined"],
)
def test_interval_kinds_stay_apart(sql, message):
    """The columns carry duckdb-delta's types, so its rules hold through the catalog too."""
    with _catalog(_FIXTURE) as mock:
        result, stdout = run(mock, sql)

    combined = stdout + result.stderr
    assert result.returncode != 0, combined
    assert message in result.stderr, combined


def test_interval_kind_filters_and_opt_in():
    with _catalog(_FIXTURE) as mock:
        result, stdout = run(
            mock,
            "SELECT list(id ORDER BY id), 'ym' FROM unity.plain.intervals WHERE ym > INTERVAL '1 month';"
            "SELECT list(id ORDER BY id), 'dt' FROM unity.plain.intervals WHERE dt = INTERVAL '1 day';"
            "SELECT list(id ORDER BY id), 'any' FROM unity.plain.intervals WHERE ym::INTERVAL = INTERVAL '0 days';",
        )

    combined = stdout + result.stderr
    assert result.returncode == 0, combined
    assert _rows(stdout) == ["[1, 5]|ym", "[4]|dt", "[4]|any"], combined


def test_a_scan_plan_attach_reads_the_log():
    """A planned scan is a parquet scan against the reported schema, which cannot decode the stored months and
    micros (wrong values nested, an internal error at top level), so a table with an interval column skips the
    plan for its log."""
    with _catalog(_FIXTURE, plan=_plan_for(_FIXTURE)) as mock:
        options = f", USE_IRC_SCAN_PLAN true, API_IRC_ENDPOINT_OVERRIDE '{mock.endpoint}'"
        result, stdout = run(mock, READ.format(at=""), attach_options=options)
        planned = [p for p in mock.requests if p.endswith("/plan")]

    combined = stdout + result.stderr
    assert result.returncode == 0, combined
    assert _rows(stdout) == READ_ROWS, combined
    assert not planned, mock.requests


def _json_only(columns, name):
    """Columns `id` and `name` only, with `name`'s type text naming no interval kind (bare `interval`), so the
    interval shows only in type_json, which the reported schema binds to first. Other interval columns are
    dropped: their type text alone would trip the gate."""
    texts = {"ym": "interval", "s": "struct<n:interval,gap:interval>"}
    kept = [c for c in columns if c["name"] in ("id", name)]
    return [
        {**c, "position": i, **({"type_text": texts[name]} if c["name"] == name else {})} for i, c in enumerate(kept)
    ]


@pytest.mark.parametrize(
    "name,query,rows",
    [
        (
            "ym",
            "SELECT id, ym FROM unity.plain.intervals WHERE id <= 2 ORDER BY id;",
            ["1|1 year 2 months", "2|-1 month"],
        ),
        ("s", "SELECT id, s.gap FROM unity.plain.intervals WHERE id <= 2 ORDER BY id;", ["1|24:00:00", "2|NULL"]),
    ],
    ids=["top_level", "nested"],
)
def test_an_interval_in_type_json_alone_skips_the_plan(name, query, rows):
    """The planned-scan gate follows the type the column binds to, not only its type text."""
    columns = _json_only(_columns(_FIXTURE), name)
    with _catalog(_FIXTURE, columns, plan=_plan_for(_FIXTURE)) as mock:
        options = f", USE_IRC_SCAN_PLAN true, API_IRC_ENDPOINT_OVERRIDE '{mock.endpoint}'"
        result, stdout = run(mock, query, attach_options=options)
        planned = [p for p in mock.requests if p.endswith("/plan")]

    combined = stdout + result.stderr
    assert result.returncode == 0, combined
    assert _rows(stdout) == rows, combined
    assert not planned, mock.requests
