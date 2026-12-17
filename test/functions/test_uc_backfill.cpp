// CopyStagedCommitToDeltaLog (src/storage/uc_table_set.cpp) without a server: against LocalFileSystem, and against
// an in-memory file system whose exclusive-create answers can be set per case (the error tag, its message, the type
// it is thrown as, whether the file appears at open or at close).
//
// Runner: the standalone `unittest_cpp` Catch executable (tag "[uc][backfill]").

#include "catch.hpp"

#include "storage/uc_table_set.hpp"

#include "duckdb.hpp"
#include "duckdb/common/file_system.hpp"
#include "test_exception_matcher.hpp"
#include "test_helpers.hpp"

#include <cerrno>

using namespace duckdb;

namespace {

struct BackfillTestContext {
	DuckDB db;
	Connection con;
	BackfillTestContext() : db(nullptr), con(db) {
	}
	ClientContext &Get() {
		return *con.context;
	}
};

const string COMMIT_JSON = "{\"commitInfo\":{\"timestamp\":1}}\n{\"add\":{\"path\":\"part-0.parquet\"}}\n";

string ReadFile(FileSystem &fs, const string &path) {
	auto handle = fs.OpenFile(path, FileOpenFlags::FILE_FLAGS_READ);
	auto size = NumericCast<size_t>(handle->GetFileSize());
	string out(size, '\0');
	if (size > 0) {
		handle->Read((void *)out.data(), NumericCast<int64_t>(size));
	}
	return out;
}

void WriteLocalFile(FileSystem &fs, const string &path, const string &content) {
	auto f = fs.OpenFile(path, FileOpenFlags::FILE_FLAGS_WRITE | FileOpenFlags::FILE_FLAGS_FILE_CREATE_NEW);
	f->Write((void *)content.data(), NumericCast<int64_t>(content.size()));
	f->Close();
}

//! How the mock answers an exclusive create of an existing path
enum class ExistsError { ERRNO_TAG, MESSAGE_ONLY, FOREIGN_TYPE, OTHER_ERRNO, UNTAGGED, FOREIGN_UNPARSABLE };

struct MockStorage {
	unordered_map<string, string> files;
	//! Like local disk and Azure: the file exists (empty) from open until Close. Else, like S3: it appears at Close,
	//! and an exclusive create that lost the race fails there.
	bool create_at_open = true;
	ExistsError exists_error = ExistsError::ERRNO_TAG;
	//! Published by "another writer" between our open and our Close (only with create_at_open = false)
	string peer_publishes_before_close;
	bool fail_on_read = false;
	//! Reads of this path fail (the source stays readable)
	string fail_reading;
	bool fail_on_write = false;
	//! Close publishes, then reports a failure anyway (an answer lost on the way back)
	bool fail_after_publish = false;
	idx_t opens_for_write = 0;

	[[noreturn]] void ThrowExists(const string &path) const {
		auto message =
		    StringUtil::Format("MockFileSystem: ExclusiveCreate specified while file already exists: %s", path);
		switch (exists_error) {
		case ExistsError::ERRNO_TAG:
			throw IOException({{"errno", std::to_string(EEXIST)}}, "MockFileSystem: '%s' already exists", path);
		case ExistsError::MESSAGE_ONLY:
			throw IOException("%s", message);
		case ExistsError::FOREIGN_TYPE:
			// What an IOException thrown by another extension looks like when its type does not match ours
			throw std::runtime_error(IOException({{"errno", std::to_string(EEXIST)}}, "%s", message).what());
		case ExistsError::OTHER_ERRNO:
			// The message matches, the tag says it is something else: the tag wins
			throw IOException({{"errno", std::to_string(EACCES)}}, "%s", message);
		case ExistsError::FOREIGN_UNPARSABLE:
			// A what() that looks like JSON but is not: ErrorData cannot parse it
			throw std::runtime_error("{storage error}");
		case ExistsError::UNTAGGED:
			// As LocalFileSystem on Windows: no errno, no message we know
			throw IOException("Cannot open file \"%s\": The file exists.", path);
		}
		throw InternalException("unreachable");
	}
};

class MockFileHandle : public FileHandle {
public:
	MockFileHandle(BaseFileSystem &fs, const string &path, FileOpenFlags flags, MockStorage &storage_p)
	    : FileHandle(fs, path, flags), storage(storage_p) {
	}

	void Close() override {
		if (!flags.OpenForWriting() || closed) {
			return;
		}
		closed = true;
		if (!storage.create_at_open) {
			if (!storage.peer_publishes_before_close.empty()) {
				storage.files[path] = storage.peer_publishes_before_close;
			}
			if (storage.files.count(path)) {
				storage.ThrowExists(path);
			}
		}
		storage.files[path] = staged;
		if (storage.fail_after_publish) {
			throw IOException("MockFileSystem: connection reset");
		}
	}

	MockStorage &storage;
	string staged;
	idx_t read_offset = 0;
	bool closed = false;
};

class MockFileSystem : public BaseFileSystem {
public:
	explicit MockFileSystem(MockStorage &storage_p) : storage(storage_p) {
	}

	string GetName() const override {
		return "MockFileSystem";
	}

	bool CanHandleFile(const string &fpath) override {
		return StringUtil::StartsWith(fpath, "mockfs://");
	}

	unique_ptr<FileHandle> OpenFile(Context &, const string &path, FileOpenFlags flags) override {
		auto exists = storage.files.count(path) > 0;
		if (flags.OpenForReading()) {
			if (!exists) {
				if (flags.ReturnNullIfNotExists()) {
					return nullptr;
				}
				throw IOException("MockFileSystem: no such file: %s", path);
			}
			return make_uniq<MockFileHandle>(*this, path, flags, storage);
		}
		REQUIRE(flags.ExclusiveCreate());
		REQUIRE_FALSE(flags.ReturnNullIfExists());
		storage.opens_for_write++;
		if (exists && storage.create_at_open) {
			storage.ThrowExists(path);
		}
		if (storage.create_at_open) {
			storage.files[path] = "";
		}
		return make_uniq<MockFileHandle>(*this, path, flags, storage);
	}

	int64_t GetFileSize(FileHandle &handle) override {
		return NumericCast<int64_t>(storage.files.at(handle.path).size());
	}

	int64_t Read(FileHandle &handle, void *buffer, int64_t nr_bytes) override {
		auto &mfh = handle.Cast<MockFileHandle>();
		if (storage.fail_on_read || mfh.path == storage.fail_reading) {
			throw IOException("MockFileSystem: simulated read failure");
		}
		const auto &content = storage.files.at(mfh.path);
		idx_t to_read = MinValue<idx_t>(content.size() - mfh.read_offset, NumericCast<idx_t>(nr_bytes));
		memcpy(buffer, content.data() + mfh.read_offset, to_read);
		mfh.read_offset += to_read;
		return NumericCast<int64_t>(to_read);
	}

	int64_t Write(FileHandle &handle, void *buffer, int64_t nr_bytes) override {
		if (storage.fail_on_write) {
			throw IOException("MockFileSystem: simulated write failure");
		}
		handle.Cast<MockFileHandle>().staged.append(static_cast<const char *>(buffer), NumericCast<size_t>(nr_bytes));
		return nr_bytes;
	}

private:
	MockStorage &storage;
};

struct MockContext {
	MockStorage storage;
	BackfillTestContext ctx;
	const string src = "mockfs://t/_delta_log/_staged_commits/00000000000000000001.uuid.json";
	const string dst = "mockfs://t/_delta_log/00000000000000000001.json";
	MockContext() {
		FileSystem::GetFileSystem(*ctx.db.instance).RegisterSubSystem(make_uniq<MockFileSystem>(storage));
		storage.files[src] = COMMIT_JSON;
	}
	bool Copy() {
		return CopyStagedCommitToDeltaLog(ctx.Get(), src, dst);
	}
};

} // namespace

TEST_CASE("Backfill on local disk: copies a missing commit, skips the same commit, refuses an incomplete one",
          "[uc][backfill]") {
	BackfillTestContext ctx;
	auto &fs = FileSystem::GetFileSystem(ctx.Get());
	string dir = TestDirectoryPath() + "/uc_backfill_local";
	fs.CreateDirectoriesRecursive(dir);
	const string src = dir + "/staged_0001.json";
	const string dst = dir + "/00000000000000000001.json";
	fs.TryRemoveFile(src);
	fs.TryRemoveFile(dst);

	// A missing source throws and leaves no dst
	REQUIRE_THROWS_MATCHES(CopyStagedCommitToDeltaLog(ctx.Get(), src, dst), std::exception,
	                       ExceptionMatches(ExceptionType::IO, Catch::Contains("")));
	REQUIRE_FALSE(fs.FileExists(dst));

	WriteLocalFile(fs, src, COMMIT_JSON);
	REQUIRE(CopyStagedCommitToDeltaLog(ctx.Get(), src, dst));
	REQUIRE(ReadFile(fs, dst) == COMMIT_JSON);

	// The same commit already there (another session copied it): skipped, untouched
	REQUIRE_FALSE(CopyStagedCommitToDeltaLog(ctx.Get(), src, dst));
	REQUIRE(ReadFile(fs, dst) == COMMIT_JSON);

	// An empty file, a prefix, or other content is never counted as backfilled, and is left as it is
	auto same_size = COMMIT_JSON;
	same_size[same_size.find("part-0")] = 'q';
	for (auto &existing :
	     {string(), COMMIT_JSON.substr(0, 31), string("{\"commitInfo\":{\"timestamp\":99}}\n"), same_size}) {
		fs.RemoveFile(dst);
		WriteLocalFile(fs, dst, existing);
		// The message depends on the platform's "exists" error (see the mock cases below)
		REQUIRE_THROWS_MATCHES(CopyStagedCommitToDeltaLog(ctx.Get(), src, dst), std::exception,
		                       ExceptionMatches(ExceptionType::IO, Catch::Contains("")));
		REQUIRE(ReadFile(fs, dst) == existing);
	}
}

TEST_CASE("Backfill recognizes 'already exists' by errno=EEXIST, by message as a fallback, across extension types",
          "[uc][backfill]") {
	for (auto error : {ExistsError::ERRNO_TAG, ExistsError::MESSAGE_ONLY, ExistsError::FOREIGN_TYPE}) {
		MockContext m;
		m.storage.exists_error = error;
		m.storage.files[m.dst] = COMMIT_JSON;
		REQUIRE_FALSE(m.Copy());
		REQUIRE(m.storage.files.at(m.dst) == COMMIT_JSON);

		m.storage.files[m.dst] = "";
		REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("exists but does not hold the staged commit"));
		REQUIRE(m.storage.files.at(m.dst).empty());
	}

	// An error we do not recognize as "exists" (another errno, or none, as on Windows): an identical dst still
	// counts; anything else at dst passes the error on as it is
	for (auto error : {ExistsError::OTHER_ERRNO, ExistsError::UNTAGGED, ExistsError::FOREIGN_UNPARSABLE}) {
		MockContext m;
		m.storage.exists_error = error;
		m.storage.files[m.dst] = COMMIT_JSON;
		REQUIRE_FALSE(m.Copy());
		m.storage.files[m.dst] = "";
		auto expected = error == ExistsError::UNTAGGED             ? "The file exists."
		                : error == ExistsError::FOREIGN_UNPARSABLE ? "{storage error}"
		                                                           : "ExclusiveCreate specified";
		REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains(expected));
		REQUIRE(m.storage.files.at(m.dst).empty());
	}
}

TEST_CASE("Backfill to a store that publishes at close: a lost race is checked like an existing file",
          "[uc][backfill]") {
	MockContext m;
	m.storage.create_at_open = false;

	REQUIRE(m.Copy());
	REQUIRE(m.storage.files.at(m.dst) == COMMIT_JSON);

	// Another writer publishes the same commit first: our Close fails with EEXIST, and the version counts
	m.storage.files.erase(m.dst);
	m.storage.peer_publishes_before_close = COMMIT_JSON;
	REQUIRE_FALSE(m.Copy());
	REQUIRE(m.storage.files.at(m.dst) == COMMIT_JSON);

	// ... other content: not counted
	m.storage.files.erase(m.dst);
	m.storage.peer_publishes_before_close = "{}";
	REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("exists but does not hold the staged commit"));
	REQUIRE(m.storage.files.at(m.dst) == "{}");
}

TEST_CASE("Backfill failures: an identical dst counts, other errors are passed on, nothing is overwritten",
          "[uc][backfill]") {
	MockContext m;
	// A source read failure happens before dst is opened
	m.storage.fail_on_read = true;
	REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("simulated read failure"));
	REQUIRE(m.storage.opens_for_write == 0);
	REQUIRE(m.storage.files.count(m.dst) == 0);
	m.storage.fail_on_read = false;

	// A write that fails leaves the empty file of the open; the next round refuses it instead of counting it
	m.storage.fail_on_write = true;
	REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("simulated write failure"));
	m.storage.fail_on_write = false;
	REQUIRE(m.storage.files.at(m.dst).empty());
	REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("exists but does not hold the staged commit"));
	REQUIRE(m.storage.files.at(m.dst).empty());
	REQUIRE(m.storage.opens_for_write == 2);

	// A Close that published but reported a failure: dst holds the commit, so it counts
	m.storage.files.erase(m.dst);
	m.storage.fail_after_publish = true;
	REQUIRE_FALSE(m.Copy());
	REQUIRE(m.storage.files.at(m.dst) == COMMIT_JSON);
	m.storage.fail_after_publish = false;

	// dst cannot be read after the create failed: the create's error is passed on, not the read's
	m.storage.files[m.dst] = COMMIT_JSON;
	m.storage.fail_reading = m.dst;
	REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("already exists") && !Catch::Contains("read failure"));
	m.storage.fail_reading.clear();

	// A failure that left nothing at dst is passed on
	m.storage.files.erase(m.dst);
	m.storage.fail_on_write = true;
	m.storage.create_at_open = false;
	REQUIRE_THROWS_WITH(m.Copy(), Catch::Contains("simulated write failure"));
	REQUIRE(m.storage.files.count(m.dst) == 0);
}
