//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-10-30 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_USER_DICTIONARY_H_
#define RIME_USER_DICTIONARY_H_

#include <string_view>
#include <time.h>

#ifndef RIME_USER_DICT_CACHE_ENABLED
#define RIME_USER_DICT_CACHE_ENABLED 1
#endif  // RIME_USER_DICT_CACHE_ENABLED
#include <rime_api.h>
#include <rime/common.h>
#include <rime/component.h>
#include <rime/dict/user_db.h>
#include <rime/dict/vocabulary.h>
#include <algorithm>
#include <unordered_map>

namespace rime {

class RIME_DLL UserDictEntryIterator : public DictEntryFilterBinder {
 public:
  UserDictEntryIterator() = default;

  void Add(an<DictEntry>&& entry);
  void SetEntries(DictEntryList&& entries);
  void SortRange(size_t start, size_t count);

  void AddFilter(DictEntryFilter filter) override;
  an<DictEntry> Peek();
  bool Next();
  bool exhausted() const { return index_ >= cache_.size(); }
  size_t cache_size() const { return cache_.size(); }

 protected:
  bool FindNextEntry();

  DictEntryList cache_;
  size_t index_ = 0;
};

using UserDictEntryCollector = map<size_t, UserDictEntryIterator>;

class Schema;
class Table;
class Prism;
class Db;
struct SyllableGraph;
struct DfsState;
struct Ticket;

class UserDictionary : public Class<UserDictionary, const Ticket&> {
 public:
  RIME_DLL UserDictionary(const string& name, an<Db> db);
  RIME_DLL virtual ~UserDictionary();

  RIME_DLL void Attach(const an<Table>& table, const an<Prism>& prism);
  RIME_DLL bool Load();
  RIME_DLL bool loaded() const;
  RIME_DLL bool readonly() const;

  RIME_DLL an<UserDictEntryCollector> Lookup(
      const SyllableGraph& syllable_graph,
      size_t start_pos,
      size_t depth_limit = 0,
      size_t predict_word_from_depth = 0,
      double initial_credibility = 0.0,
      size_t skip_end_below = 0);
  // skip_end_below > 0：终点小于它的词条不招募（调用方已持有，见
  // ScriptTranslator 的组句词图跨帧记忆）；遍历本身不变。
  RIME_DLL size_t LookupWords(UserDictEntryIterator* result,
                              const string& input,
                              bool predictive,
                              size_t limit = 0,
                              string* resume_key = NULL);
  RIME_DLL bool UpdateEntry(const DictEntry& entry, int commits);
  RIME_DLL bool UpdateEntry(const DictEntry& entry,
                            int commits,
                            const string& new_entry_prefix);
  RIME_DLL bool UpdateTickCount(TickCount increment);

  RIME_DLL bool NewTransaction();
  RIME_DLL bool RevertRecentTransaction();
  RIME_DLL bool CommitPendingTransaction();

  // Rebuild the in-memory cache from DB.
  // Call this after any external DB modification (sync/merge/restore).
  RIME_DLL bool Reload();

  const string& name() const { return name_; }
  TickCount tick() const { return tick_; }

  RIME_DLL static an<DictEntry> CreateDictEntry(const string& key,
                                                const string& value,
                                                TickCount present_tick,
                                                double credibility = 0.0,
                                                double quality_len = 0.0,
                                                string* full_code = nullptr);

 protected:
  bool Initialize();
  bool FetchTickCount();
  bool TranslateCodeToString(const Code& code, string* result);
  bool AppendSyllable(SyllableId syllable_id, string* result);
  void DfsLookup(const SyllableGraph& syll_graph,
                 size_t current_pos,
                 const string& current_prefix,
                 DfsState* state);

 private:
  struct CacheEntry {
    std::string_view
        code;  // pinyin code like "ni hao"; points into cache_blob_
    std::string_view text;  // entry text; points into cache_blob_
    double dee;             // difficulty estimate
    int commits;
    TickCount tick;
  };

  struct PendingUpdate {
    enum Type { kAdd, kUpdate, kDelete };
    Type type;
    string code;
    string text;
    double dee;
    int commits;
    TickCount tick;
  };

  struct CacheState {
    TickCount tick = 0;
    time_t transaction_time = 0;
    bool cache_built = false;
    TickCount cache_built_tick = 0;
    std::string cache_blob;
    vector<CacheEntry> cache;
    std::unordered_map<string, PendingUpdate> pending;
  };

  static an<CacheState> GetCacheState(const an<Db>& db);

  string name_;
  an<Db> db_;
  an<Table> table_;
  an<Prism> prism_;
  hash_map<string, SyllableId> syllabary_;
  hash_map<SyllableId, string> rev_syllabary_;
  an<CacheState> cache_state_;
  TickCount& tick_;
  time_t& transaction_time_;
  bool& cache_built_;
  TickCount& cache_built_tick_;
  std::string& cache_blob_;
  vector<CacheEntry>& cache_;
  std::unordered_map<string, PendingUpdate>& pending_;

  bool BuildCache();
  // pending_（已提交但尚未并进 cache_ 的词条）的查找索引，见 .cpp 同名注释。
  // CacheLookup 原先在每个图节点上把 pending_ 整表扫两遍做字符串比较，
  // 是"用着用着变慢"的主因。
  struct PendingIndex {
    std::vector<const PendingUpdate*> items;  // 与 pending_ 的遍历顺序一致
    std::unordered_map<string, std::vector<size_t>> by_code;
    std::vector<string> codes;                // 码串升序（判"有没有更长的"）
    size_t indexed_size = static_cast<size_t>(-1);
    size_t indexed_buckets = 0;
  };
  PendingIndex pending_index_;
  const PendingIndex& PendingIndexSnapshot();
  // Lookup 进行期间生效的终点下限（见 Lookup 的 skip_end_below）。
  size_t skip_end_below_ = 0;
  // Lookup 进行期间生效的终点下限（见 Lookup 的 skip_end_below）。
  struct TrieNode {
    size_t lo = 0;                // cache_ 里以该音节路径为前缀的词条区间 [lo, hi)
    size_t hi = 0;
    std::vector<SyllableId> ids;  // 子音节 id 升序，与 children 平行
    std::vector<int32_t> children;
  };
  std::vector<TrieNode> trie_;
  bool trie_valid_ = false;
  void BuildTrie();
  int32_t TrieChild(int32_t node, SyllableId id) const;
  std::vector<CacheEntry>::iterator LowerBoundByTrie(int32_t child,
                                                        int32_t parent);
  void CacheLookup(const SyllableGraph& syll_graph,
                   size_t current_pos,
                   const string& current_prefix,
                   DfsState* state);
  void RecruitCacheEntry(const CacheEntry& entry,
                         size_t end_pos,
                         const Code& code,
                         TickCount present_tick,
                         double credibility,
                         double quality_len,
                         hash_map<int, DictEntryList>* result);
  void RecruitPredictiveEntry(const CacheEntry& entry,
                              size_t end_pos,
                              size_t matching_code_size,
                              TickCount present_tick,
                              double credibility,
                              double quality_len,
                              hash_map<int, DictEntryList>* result);
  bool starts_with(std::string_view s, const string& prefix) const;
};

class UserDictionaryComponent : public UserDictionary::Component {
 public:
  UserDictionaryComponent();
  UserDictionary* Create(const Ticket& ticket);
  UserDictionary* Create(const string& dict_name, const string& db_class);

 private:
  hash_map<string, weak<Db>> db_pool_;
};

}  // namespace rime

#endif  // RIME_USER_DICTIONARY_H_
