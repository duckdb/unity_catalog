-- id_interval: id INT + Spark-written interval columns of both kinds, sub-kinds and nested.
-- Spark is the writer: INT32 months / INT64 micros in parquet, as in duckdb-delta's
-- data/inlined/interval/spark_interval (the mock twin is test/functions/test_interval_types.py).
-- Databricks creates it with a plain CREATE TABLE. The listing in interval.test checks that the
-- type maps read the type_text / type_json Databricks reports for these columns.
-- Run via `databricks-gen from-sql`.
CREATE OR REPLACE TABLE {table_name} (
    id INT,
    ym INTERVAL YEAR TO MONTH,
    y INTERVAL YEAR,
    dt INTERVAL DAY TO SECOND,
    h INTERVAL HOUR,
    s STRUCT<n: INTERVAL YEAR TO MONTH, gap: INTERVAL DAY TO SECOND>,
    l ARRAY<INTERVAL YEAR TO MONTH>,
    m MAP<STRING, INTERVAL DAY TO SECOND>
);

INSERT INTO {table_name} VALUES
    (1, INTERVAL '1-2' YEAR TO MONTH, INTERVAL '2' YEAR, INTERVAL '3 04:05:06.789123' DAY TO SECOND,
        INTERVAL '25' HOUR, named_struct('n', INTERVAL '1' MONTH, 'gap', INTERVAL '1' DAY),
        array(INTERVAL '1' MONTH, INTERVAL '-2' MONTH), map('a', INTERVAL '36' HOUR)),
    (2, INTERVAL '-1' MONTH, INTERVAL '-1' YEAR, INTERVAL '-0.000001' SECOND, INTERVAL '-1' HOUR,
        named_struct('n', INTERVAL '-1' YEAR, 'gap', NULL), array(), map('b', INTERVAL '-24' HOUR)),
    (3, NULL, NULL, NULL, NULL, NULL, NULL, NULL)
