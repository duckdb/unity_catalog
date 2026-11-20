//===----------------------------------------------------------------------===//
//                         DuckDB
//
// storage/uc_table_set.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "storage/uc_table_entry.hpp"
#include "uc_mutex_protected.hpp"
#include "duckdb/common/optional_idx.hpp"
#include "duckdb/common/pair.hpp"
#include "duckdb/common/atomic.hpp"

namespace duckdb {
class BoundAtClause;
struct AttachInfo;
struct CreateTableInfo;
class LogicalCreateTable;
class PhysicalOperator;
class PhysicalPlanGenerator;
class UCResult;
class UnityCatalog;
class UCSchemaEntry;

// Mutable catalog-managed commit state for one table, read together when building an
// UpdateTable (add-commit) request. etag is the optimistic-concurrency token (assert-etag);
// backfilled_version is the backfill watermark (sent via set-latest-backfilled-version). They
// must be read as a consistent snapshot: a torn read could pair a stale etag with a newer
// watermark. Wrapped in MutexProtected (TableInformation::commit_state) so the pair is only ever
// accessed under its lock — copy a snapshot out via with_locked() to use past the critical section.
struct UCCommitState {
	string etag; // from LoadTable response; sent as assert-etag in UpdateTable (add-commit) calls
	// Delta CMT backfill: on InternalAttach, LoadTable returns outstanding staged commits;
	// BackfillCommits copies them into _delta_log/ and advances this watermark.
	// backfilled_version = newest version copied into _delta_log/ (a plain Delta reader sees it
	// without the catalog gate). Versions <= it are skipped to avoid redundant S3 round-trips.
	optional_idx backfilled_version; // highest version copied; invalid until the first backfill
};

//! Copy the staged Delta commit `src` to `dst` in `_delta_log/` with an exclusive create. True when it copied, false
//! when `dst` already holds exactly that commit; throws otherwise, including when `dst` exists with other content,
//! so the caller does not count the version as backfilled
bool CopyStagedCommitToDeltaLog(ClientContext &context, const string &src, const string &dst);

class TableInformation {
public:
	TableInformation(UnityCatalog &catalog, UCSchemaEntry &schema) : catalog(catalog), schema(schema) {
	}

public:
	optional_ptr<CatalogEntry> GetVersion(ClientContext &context, const EntryLookupInfo &lookup);
	optional_ptr<Catalog> GetInternalCatalog();
	//! Vends the table's storage credentials as a secret for the current transaction only, so it must run in the
	//! transaction that does the I/O
	void RefreshCredentials(ClientContext &context);
	void InternalAttach(ClientContext &context);
	void InternalDetach(ClientContext &context, const lock_guard<mutex> &_attach_lock);
	void InternalCheckpoint(ClientContext &context, bool force);
	bool IsCatalogManaged() const;
	//! Whether a planned scan reads this table right, judged by what the catalog reports of it
	bool ScanPlanCanRead() const;
	// is_dirty still lives under attach_lock; the guard-by-ref proves the caller holds it (idiom
	// from InternalDetach). commit_state moved to a MutexProtected member below.
	void MarkDirty(const lock_guard<mutex> &_attach_lock);

	void ThrowNoDeltaTable() const;

private:
	//! Whether the catalog, not the Delta log, reports the table feature as `supported`
	bool HasDeltaFeature(const string &feature) const;
	//! location holds no Delta table -> null; other failures throw
	unique_ptr<CatalogEntry> EntryFromDeltaLog(ClientContext &context, const EntryLookupInfo &lookup_info);
	void ThrowIfUnreadableColumns() const;
	//! Refuses a read that would bind to the reported schema while it cannot stand in for the log: a column of a type
	//! this build cannot read, or an interval column
	void ThrowIfReportCannotStandIn() const;
	string EntryKey(optional_ptr<BoundAtClause> at = nullptr) const;
	string AttachedCatalogName() const;
	// Copies outstanding staged commits to _delta_log/ (file I/O, NOT under commit_state's lock).
	// Takes the current watermark, returns the highest version successfully copied.
	optional_idx BackfillCommits(ClientContext &context, const vector<UCAPICommit> &commits,
	                             optional_idx backfilled_version);
	bool is_dirty = false;

public:
	// commit_state {etag, backfilled_version}: accessed only via with_locked(), so the pair is never
	// torn and there is no unlocked path. Public is safe — MutexProtected gates every access.
	MutexProtected<UCCommitState> commit_state;
	UnityCatalog &catalog;
	UCSchemaEntry &schema;
	unique_ptr<UCAPITable> table_data;
	shared_ptr<AttachedDatabase> internal_attached_database;
	optional_ptr<Transaction> active_transaction;

	//! Guards is_dirty and internal_attached_database (commit_state is now self-guarding above)
	//
	// TODO(locks): widen the MutexProtected pattern used by commit_state to also cover is_dirty and
	// internal_attached_database — fold all three into a single MutexProtected<AttachState> and drop
	// this bare mutex. That makes unlocked access unrepresentable (subsuming the TODO(race) reads of
	// internal_attached_database in GetInternalCatalog/InternalCheckpoint). It MUST stay ONE protected
	// struct to preserve InternalAttach's single critical section across all three.
	mutex attach_lock;

	// UC reported schema; from the "List tables" API result, used when the resolved schema is
	// unavailable, e.g. SHOW TABLES; resolved schema from the Delta log is authoritative, and
	// owned by the UCTransaction.
	//
	// Written once before this TableInformation is reachable, and never reassigned: safe to read.
	unique_ptr<CatalogEntry> reported;

	// Columns of `reported` marked UNKNOWN since we cannot handle them; used for error text.
	vector<pair<string, string>> unreadable_columns;
	// Columns of `reported` that hold an interval, at any depth, as (name, type_text).
	vector<pair<string, string>> interval_columns;
};

//! An EXTERNAL create on its way to UC: where its version 0 goes, and what undoing it must know
struct UCExternalCreate {
	string catalog_name;
	string schema_name;
	string table_name;
	//! Evaluated from the statement's `location`, absolute
	string location;
	//! Whether the location was a local directory that did not exist yet, which a failed create may remove again
	bool created_directory = false;
	//! Whether this statement committed the version 0 at the location; set once known. False when IF NOT EXISTS found
	//! a Delta table there and delta skipped the create: that table's files are never removed.
	bool wrote_version_zero = false;
	OnCreateConflict on_conflict = OnCreateConflict::ERROR_ON_CONFLICT;
};

//! A managed create on its way to UC: the table UC staged for it, whose location version 0 goes to. UC owns that
//! location, so a failed registration removes nothing there (delta still removes the files of a write that fails
//! before its commit).
struct UCManagedCreate {
	string catalog_name;
	string schema_name;
	string table_name;
	UCAPIStagingTable staging;
	OnCreateConflict on_conflict = OnCreateConflict::ERROR_ON_CONFLICT;
	//! Set once a statement runs with this staging, so that no later plan reuses it
	shared_ptr<atomic<bool>> staging_used;
};

class UCTableSet {
public:
	explicit UCTableSet(UCSchemaEntry &schema);

public:
	optional_ptr<CatalogEntry> CreateTable(ClientContext &context, BoundCreateTableInfo &info);
	//! CREATE TABLE AS: writes version 0 with the query's rows through delta, then registers it. With a location the
	//! table is EXTERNAL; without one UC stages a MANAGED table and version 0 commits through its committer.
	PhysicalOperator &PlanCreateTableAs(ClientContext &context, PhysicalPlanGenerator &planner, LogicalCreateTable &op,
	                                    PhysicalOperator &plan);
	//! Registers the version 0 a CREATE TABLE AS committed at `create.location`; removes what it wrote if UC refuses
	//! it. False when IF NOT EXISTS found the name taken at registration, so nothing was created.
	bool FinishExternalCreateTableAs(ClientContext &context, const UCExternalCreate &create);
	//! Registers the version 0 a managed CREATE TABLE AS committed at the staging location; keeps the files whatever
	//! happens. False as FinishExternalCreateTableAs.
	bool FinishManagedCreateTableAs(ClientContext &context, const UCManagedCreate &create);
	void AlterTable(ClientContext &context, AlterTableInfo &info);

	optional_ptr<CatalogEntry> GetEntry(ClientContext &context, const EntryLookupInfo &lookup);
	void DropEntry(ClientContext &context, DropInfo &info);
	void Scan(ClientContext &context, const std::function<void(CatalogEntry &)> &callback);
	void ClearEntries();
	//! Load again on the next lookup, keeping the entries already loaded. Tables this set handed out stay
	//! valid, which ClearEntries() cannot promise: each one may own an attached delta database.
	void MarkNeedsReload();
	void OnDetach(ClientContext &context);
	// void Checkpoint(ClientContext &context, bool force); TODO: remove/update (see definition)
	void CheckpointTable(ClientContext &context, const string &table_name, bool force = false);

protected:
	void LoadEntries(ClientContext &context, const lock_guard<mutex> &_entry_lock);

	void AlterTable(ClientContext &context, RenameTableInfo &info);
	void AlterTable(ClientContext &context, RenameColumnInfo &info);
	void AlterTable(ClientContext &context, AddColumnInfo &info);
	void AlterTable(ClientContext &context, RemoveColumnInfo &info);

private:
	//! Fills `create` for the statement's `location`, pinning the evaluated location in `base`. False when the name
	//! is taken and the statement says IF NOT EXISTS; throws when it is taken otherwise.
	bool PrepareExternalCreate(ClientContext &context, CreateTableInfo &base, UCExternalCreate &create);
	//! The delta attachment an EXTERNAL create writes version 0 through: child-catalog mode, no parent commit
	static AttachInfo ExternalAttachInfo(const UCExternalCreate &create);
	//! Registers `committed` as EXTERNAL, removing what was written if that fails. False as
	//! FinishExternalCreateTableAs.
	bool RegisterExternalCreate(ClientContext &context, const UCExternalCreate &create,
	                            const UCAPICommittedTable &committed);

	//! Stages the table with UC, or reuses a staging of it this connection made for a plan that never ran, and puts
	//! what UC requires of it into `base`'s options, with credentials for the staging location. False when UC has the
	//! name and the statement says IF NOT EXISTS; throws when it has it otherwise.
	bool PrepareManagedCreate(ClientContext &context, CreateTableInfo &base, UCManagedCreate &create);
	//! The delta attachment a managed create writes version 0 through: child-catalog mode, committing through this
	//! catalog
	AttachInfo ManagedAttachInfo(const UCManagedCreate &create) const;
	//! Registers `committed` as MANAGED under the staged table id. False as FinishExternalCreateTableAs.
	bool RegisterManagedCreate(ClientContext &context, const UCManagedCreate &create,
	                           const UCAPICommittedTable &committed);

	//! Whether this session's listing of the schema has `name`, loading it if it is not loaded yet
	bool HasListedEntry(ClientContext &context, const string &name);

	// Ensure tables are loaded exactly once, must be done before entry_lock.
	void EnsureLoaded(ClientContext &context);

	UnityCatalog &catalog;
	UCSchemaEntry &schema;
	mutex load_lock; // Guard is_loaded
	mutex entry_lock;
	case_insensitive_map_t<TableInformation> tables;
	bool is_loaded = false;
};

} // namespace duckdb
