"""Driver for interval.test -- reading Spark-written interval columns from Unity Catalog.

Paired read: @requires(access="ro") references the premade id_interval table (see
test/databricks/data/id_interval.sql) and injects CATALOG/SCHEMA. The read catalog is
config.READ_CATALOG (env: DATABRICKS_READ_CATALOG).

The one catalog that reports interval columns: OSS Unity Catalog refuses to register them, so
this pins how Databricks spells them (the listing types them only if the type maps know it).
"""

from ducktest import requires, run_paired

from uc.databricks import config


@requires(source=f"{config.READ_CATALOG}.main.id_interval", access="ro")
def test_interval(request, resources):
    run_paired(request, env=resources.env)
