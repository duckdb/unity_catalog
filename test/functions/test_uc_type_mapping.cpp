// Server-free unit coverage of UCUtils::TypeToLogicalType (src/uc_utils.cpp), the type text map a
// column falls back to when the catalog sends no type_json. The nested spellings need a table per
// shape to reach from a live catalog, so they are pinned here.
//
// Runner: the standalone `unittest_cpp` Catch executable -- see test_uc_irc_expression.cpp
// (build with `--target unittest_cpp`, filter tag "[uc][types]").

#include "catch.hpp"
#include "test_exception_matcher.hpp"

#include "uc_utils.hpp"

using namespace duckdb;

namespace {

LogicalType Map(const string &type_text) {
	return UCUtils::TypeToLogicalType(type_text);
}

} // namespace

TEST_CASE("uc types: scalars", "[uc][types]") {
	CHECK(Map("tinyint") == LogicalType::TINYINT);
	CHECK(Map("smallint") == LogicalType::SMALLINT);
	CHECK(Map("int") == LogicalType::INTEGER);
	CHECK(Map("bigint") == LogicalType::BIGINT);
	CHECK(Map("long") == LogicalType::BIGINT);
	CHECK(Map("float") == LogicalType::FLOAT);
	CHECK(Map("double") == LogicalType::DOUBLE);
	CHECK(Map("boolean") == LogicalType::BOOLEAN);
	CHECK(Map("date") == LogicalType::DATE);
	CHECK(Map("binary") == LogicalType::BLOB);
	CHECK(Map("void") == LogicalType::SQLNULL);
	CHECK(Map("timestamp") == LogicalType::TIMESTAMP_TZ);
	CHECK(Map("timestamp_ntz") == LogicalType::TIMESTAMP);
	CHECK(Map("variant") == LogicalType::VARIANT());
}

TEST_CASE("uc types: every string spelling collapses to VARCHAR", "[uc][types]") {
	CHECK(Map("string") == LogicalType::VARCHAR);
	CHECK(Map("char") == LogicalType::VARCHAR);
	CHECK(Map("char(10)") == LogicalType::VARCHAR);
	CHECK(Map("varchar(255)") == LogicalType::VARCHAR);
}

TEST_CASE("uc types: decimal carries precision and scale", "[uc][types]") {
	CHECK(Map("decimal(10,2)") == LogicalType::DECIMAL(10, 2));
	CHECK(Map("decimal(38,0)") == LogicalType::DECIMAL(38, 0));
	CHECK(Map("decimal(1,1)") == LogicalType::DECIMAL(1, 1));
}

TEST_CASE("uc types: array", "[uc][types]") {
	CHECK(Map("array<int>") == LogicalType::LIST(LogicalType::INTEGER));
	CHECK(Map("array<variant>") == LogicalType::LIST(LogicalType::VARIANT()));
	CHECK(Map("array<array<string>>") == LogicalType::LIST(LogicalType::LIST(LogicalType::VARCHAR)));
}

TEST_CASE("uc types: map", "[uc][types]") {
	CHECK(Map("map<string,int>") == LogicalType::MAP(LogicalType::VARCHAR, LogicalType::INTEGER));
	CHECK(Map("map<string,variant>") == LogicalType::MAP(LogicalType::VARCHAR, LogicalType::VARIANT()));
	CHECK(Map("map<string,map<string,int>>") ==
	      LogicalType::MAP(LogicalType::VARCHAR, LogicalType::MAP(LogicalType::VARCHAR, LogicalType::INTEGER)));
	CHECK(Map("map<string,decimal(10,2)>") == LogicalType::MAP(LogicalType::VARCHAR, LogicalType::DECIMAL(10, 2)));
}

TEST_CASE("uc types: struct", "[uc][types]") {
	CHECK(Map("struct<a:int,b:string>") ==
	      LogicalType::STRUCT({{"a", LogicalType::INTEGER}, {"b", LogicalType::VARCHAR}}));
	CHECK(Map("struct<v:variant>") == LogicalType::STRUCT({{"v", LogicalType::VARIANT()}}));
	CHECK(Map("struct<a:decimal(10,2),b:varchar(5)>") ==
	      LogicalType::STRUCT({{"a", LogicalType::DECIMAL(10, 2)}, {"b", LogicalType::VARCHAR}}));
	CHECK(Map("struct<a:struct<b:int,c:string>,d:decimal(9,3)>") ==
	      LogicalType::STRUCT({{"a", LogicalType::STRUCT({{"b", LogicalType::INTEGER}, {"c", LogicalType::VARCHAR}})},
	                           {"d", LogicalType::DECIMAL(9, 3)}}));
}

TEST_CASE("uc types: variant nested in every container", "[uc][types]") {
	CHECK(Map("array<struct<v:variant>>") == LogicalType::LIST(LogicalType::STRUCT({{"v", LogicalType::VARIANT()}})));
	CHECK(Map("map<string,array<variant>>") ==
	      LogicalType::MAP(LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARIANT())));
	CHECK(Map("struct<vs:array<variant>>") == LogicalType::STRUCT({{"vs", LogicalType::LIST(LogicalType::VARIANT())}}));
}

// Spark's interval names read as the two kinds duckdb-delta reads them as: INTERVAL under an alias.
static const LogicalType YEAR_MONTH = LogicalType(LogicalTypeId::INTERVAL).WithAlias("INTERVAL_YEAR_MONTH");
static const LogicalType DAY_TIME = LogicalType(LogicalTypeId::INTERVAL).WithAlias("INTERVAL_DAY_TIME");

static LogicalType MapJson(const string &delta_type) {
	return UCUtils::TypeFromJson("{\"name\":\"c\",\"type\":" + delta_type + ",\"nullable\":true,\"metadata\":{}}");
}

TEST_CASE("uc types: every Spark interval name maps to its kind", "[uc][types]") {
	for (auto name : {"interval year", "interval month", "interval year to month"}) {
		INFO(name);
		// == compares the alias too, so a plain INTERVAL or the other kind fails
		CHECK(Map(name) == YEAR_MONTH);
		CHECK(MapJson(string("\"") + name + "\"") == YEAR_MONTH);
	}
	for (auto name : {"interval day", "interval day to hour", "interval day to minute", "interval day to second",
	                  "interval hour", "interval hour to minute", "interval hour to second", "interval minute",
	                  "interval minute to second", "interval second"}) {
		INFO(name);
		CHECK(Map(name) == DAY_TIME);
		CHECK(MapJson(string("\"") + name + "\"") == DAY_TIME);
	}
}

TEST_CASE("uc types: intervals nested in every container", "[uc][types]") {
	CHECK(Map("array<interval year to month>") == LogicalType::LIST(YEAR_MONTH));
	CHECK(Map("map<string,interval day to second>") == LogicalType::MAP(LogicalType::VARCHAR, DAY_TIME));
	CHECK(Map("struct<n:interval year to month,gap:interval day to second>") ==
	      LogicalType::STRUCT({{"n", YEAR_MONTH}, {"gap", DAY_TIME}}));
	CHECK(MapJson(R"({"type":"array","elementType":"interval year to month","containsNull":true})") ==
	      LogicalType::LIST(YEAR_MONTH));
	CHECK(
	    MapJson(R"({"type":"map","keyType":"string","valueType":"interval day to second","valueContainsNull":true})") ==
	    LogicalType::MAP(LogicalType::VARCHAR, DAY_TIME));
	CHECK(MapJson(R"({"type":"struct","fields":[)"
	              R"({"name":"n","type":"interval year to month","nullable":true,"metadata":{}},)"
	              R"({"name":"gap","type":"interval day to second","nullable":true,"metadata":{}}]})") ==
	      LogicalType::STRUCT({{"n", YEAR_MONTH}, {"gap", DAY_TIME}}));
	CHECK(Map("interval day") != YEAR_MONTH);
	CHECK(Map("interval day") != LogicalType::INTERVAL);
}

TEST_CASE("uc types: an interval name Spark cannot write throws", "[uc][types]") {
	for (auto name :
	     {"interval", "interval ", "interval year to second", "interval month to year", "interval second to day",
	      "interval day to day", "interval days", "interval year to", "interval week"}) {
		INFO(name);
		CHECK_THROWS_MATCHES(Map(name), std::exception,
		                     ExceptionMatches(ExceptionType::NOT_IMPLEMENTED, Catch::Contains("")));
		CHECK_THROWS_MATCHES(MapJson(string("\"") + name + "\""), std::exception,
		                     ExceptionMatches(ExceptionType::NOT_IMPLEMENTED, Catch::Contains("")));
	}
}

TEST_CASE("uc types: unmapped or malformed type text throws", "[uc][types]") {
	CHECK_THROWS_WITH(Map(""), Catch::Contains("Tried to fallback to unknown type for ''"));
	CHECK_THROWS_WITH(Map("interval"), Catch::Contains("Tried to fallback to unknown type for 'interval'"));
	CHECK_THROWS_WITH(Map("decimal(10"), Catch::Contains("Tried to fallback to unknown type for 'decimal(10'"));
	CHECK_THROWS_WITH(Map("array<int"), Catch::Contains("Tried to fallback to unknown type for 'array<int'"));
	CHECK_THROWS_WITH(Map("struct<a>"), Catch::Contains("Invalid struct child type specifier: a"));
	CHECK_THROWS_WITH(Map("map<int>"), Catch::Contains("Invalid map specification with 1 types"));
	CHECK_THROWS_WITH(Map("array<nosuch>"), Catch::Contains("Tried to fallback to unknown type for 'nosuch'"));
	// An empty child list must throw, not scan past the closing '>'.
	CHECK_THROWS_WITH(Map("struct<>"), Catch::Contains("Invalid struct child type specifier: "));
	CHECK_THROWS_WITH(Map("map<>"), Catch::Contains("Tried to fallback to unknown type for ''"));
}
