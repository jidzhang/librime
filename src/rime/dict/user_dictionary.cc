//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-10-30 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <cfloat>
#include <cmath>
#include <mutex>
#include <boost/algorithm/string.hpp>
#include <boost/scope_exit.hpp>
#include <rime/common.h>
#include <rime/language.h>
#include <rime/schema.h>
#include <rime/service.h>
#include <rime/ticket.h>
#include <rime/algo/dynamics.h>
#include <rime/algo/syllabifier.h>
#include <rime/algo/strings.h>
#include <rime/dict/db.h>
#include <rime/dict/table.h>
#include <rime/dict/user_dictionary.h>
#include <rime/dict/vocabulary.h>

namespace rime {

struct DfsState {
  size_t depth_limit;
  size_t predict_word_from_depth;
  TickCount present_tick;
  Code code;
  vector<double> credibility;
  vector<double> quality_len;
  hash_map<int, DictEntryList> query_result;
  an<DbAccessor> accessor;
  string key;
  string value;
  // CacheLookup 的音节码串缓冲：进递归追加、退递归截回，不每节点重建。
  string code_prefix;
  // CacheLookup 走的前缀树节点路径（根在前）。
  std::vector<int32_t> trie_path;

  size_t depth() const { return code.size(); }

  bool IsExactMatch(const string& prefix) {
    return boost::starts_with(key, prefix + '\t');
  }
  bool IsPrefixMatch(const string& prefix) {
    return boost::starts_with(key, prefix);
  }
  void RecruitEntry(size_t pos,
                    hash_map<string, SyllableId>* syllabary = nullptr);
  bool NextEntry() {
    if (!accessor->GetNextRecord(&key, &value)) {
      key.clear();
      value.clear();
      return false;  // reached the end
    }
    return true;
  }
  bool ForwardScan(const string& prefix) {
    if (!accessor->Jump(prefix)) {
      return false;
    }
    return NextEntry();
  }
  bool Backdate(const string& prefix) {
    DLOG(INFO) << "backdate; prefix: " << prefix;
    if (!accessor->Reset()) {
      LOG(WARNING) << "backdating failed for '" << prefix << "'.";
      return false;
    }
    return NextEntry();
  }
};

void DfsState::RecruitEntry(size_t pos,
                            hash_map<string, SyllableId>* syllabary) {
  string full_code;
  auto e = UserDictionary::CreateDictEntry(
      key, value, present_tick, credibility.back(), quality_len.back(),
      syllabary ? &full_code : nullptr);
  if (e) {
    if (syllabary) {
      vector<string> syllables =
          strings::split(full_code, " ", strings::SplitBehavior::SkipToken);
      Code numeric_code;
      for (auto s = syllables.begin(); s != syllables.end(); ++s) {
        auto found = syllabary->find(*s);
        if (found == syllabary->end()) {
          LOG(ERROR) << "failed to recruit dict entry '" << e->text
                     << "', unrecognized syllable: " << *s;
          return;
        }
        numeric_code.push_back(found->second);
      }
      e->code = numeric_code;
      e->matching_code_size = code.size();
    } else {
      e->code = code;
    }
    DLOG(INFO) << "add entry at pos " << pos;
    query_result[pos].push_back(e);
  }
}

// UserDictEntryIterator members

void UserDictEntryIterator::Add(an<DictEntry>&& entry) {
  cache_.push_back(std::move(entry));
}

void UserDictEntryIterator::SetEntries(DictEntryList&& entries) {
  cache_ = std::move(entries);
}

void UserDictEntryIterator::SortRange(size_t start, size_t count) {
  cache_.SortRange(start, count);
}

void UserDictEntryIterator::AddFilter(DictEntryFilter filter) {
  DictEntryFilterBinder::AddFilter(filter);
  // the introduced filter could invalidate the current or even all the
  // remaining entries
  while (!exhausted() && !filter_(Peek())) {
    FindNextEntry();
  }
}

an<DictEntry> UserDictEntryIterator::Peek() {
  if (exhausted()) {
    return nullptr;
  }
  return cache_[index_];
}

bool UserDictEntryIterator::FindNextEntry() {
  if (exhausted()) {
    return false;
  }
  ++index_;
  return !exhausted();
}

bool UserDictEntryIterator::Next() {
  if (!FindNextEntry()) {
    return false;
  }
  while (filter_ && !filter_(Peek())) {
    if (!FindNextEntry()) {
      return false;
    }
  }
  return true;
}

// UserDictionary members

an<UserDictionary::CacheState> UserDictionary::GetCacheState(const an<Db>& db) {
  static std::mutex mutex;
  static std::unordered_map<Db*, weak<CacheState>> states;
  std::lock_guard<std::mutex> lock(mutex);
  for (auto it = states.begin(); it != states.end();) {
    if (it->second.expired())
      it = states.erase(it);
    else
      ++it;
  }
  if (!db)
    return New<CacheState>();
  auto& slot = states[db.get()];
  auto state = slot.lock();
  if (!state) {
    state = New<CacheState>();
    slot = state;
  }
  return state;
}

UserDictionary::UserDictionary(const string& name, an<Db> db)
    : name_(name),
      db_(db),
      cache_state_(GetCacheState(db)),
      tick_(cache_state_->tick),
      transaction_time_(cache_state_->transaction_time),
      cache_built_(cache_state_->cache_built),
      cache_built_tick_(cache_state_->cache_built_tick),
      cache_blob_(cache_state_->cache_blob),
      cache_(cache_state_->cache),
      pending_(cache_state_->pending) {}

UserDictionary::~UserDictionary() {
  if (loaded()) {
    CommitPendingTransaction();
  }
}

void UserDictionary::Attach(const an<Table>& table, const an<Prism>& prism) {
  table_ = table;
  prism_ = prism;
}

bool UserDictionary::Load() {
  if (!db_ || db_->disabled())
    return false;
  if (!db_->loaded() && !db_->Open()) {
    // try to recover managed db in available work thread
    Deployer& deployer(Service::instance().deployer());
    auto task = DeploymentTask::Require("userdb_recovery_task");
    if (task && Is<Recoverable>(db_) && !deployer.IsWorking()) {
      deployer.ScheduleTask(an<DeploymentTask>(task->Create(db_)));
      deployer.StartWork();
    }
    return false;
  }
  if (!(FetchTickCount() || Initialize()))
    return false;
#if RIME_USER_DICT_CACHE_ENABLED
  if (!cache_built_)
    BuildCache();
#endif
  return true;
}

bool UserDictionary::loaded() const {
  return db_ && !db_->disabled() && db_->loaded();
}

bool UserDictionary::readonly() const {
  return db_ && db_->readonly();
}

// this is a one-pass scan for the user db which supports sequential access
// in alphabetical order (of syllables).
// each call to DfsLookup() searches for matching phrases at a given
// start position: current_pos.
// there may be multiple edges that start at current_pos, and ends at different
// positions after current_pos. on each edge, there can be multiple syllables
// the spelling on the edge maps to.
// in order to enable forward scanning and to avoid backdating, our strategy is:
// sort all those syllables from edges that starts at current_pos, so that
// the syllables are in the same alphabetical order as the user db's.
// this having been done by transposing the syllable graph into
// SyllableGraph::index.
// however, in the case of 'shsh' which could be the abbreviation of either
// 'sh(a) sh(i)' or 'sh(a) s(hi) h(ou)',
// we now have to give up the latter path in order to avoid backdating.

// update: 2013-06-25
// to fix the following issue, we have to reintroduce backdating in db scan:
// given aaa=A, b=B, ab=C, derive/^(aa)a$/$1/,
// the input 'aaab' can be either aaa'b=AB or aa'ab=AC.
// note that backdating works only for normal or fuzzy spellings, but not for
// abbreviations such as 'shsh' in the previous example.

void UserDictionary::DfsLookup(const SyllableGraph& syll_graph,
                               size_t current_pos,
                               const string& current_prefix,
                               DfsState* state) {
  auto index = syll_graph.indices.find(current_pos);
  if (index == syll_graph.indices.end()) {
    return;
  }
  DLOG(INFO) << "dfs lookup starts from " << current_pos;
  string prefix;
  for (const auto& spelling : index->second) {
    DLOG(INFO) << "prefix: '" << current_prefix << "'"
               << ", syll_id: " << spelling.first
               << ", num_spellings: " << spelling.second.size();
    state->code.push_back(spelling.first);
    BOOST_SCOPE_EXIT((&state)) {
      state->code.pop_back();
    }
    BOOST_SCOPE_EXIT_END
    if (!TranslateCodeToString(state->code, &prefix))
      continue;
    for (size_t i = 0; i < spelling.second.size(); ++i) {
      auto props = spelling.second[i];
      if (i > 0 && props->type >= kAbbreviation)
        continue;
      state->credibility.push_back(state->credibility.back() +
                                   props->credibility);
      size_t end_pos = props->end_pos;
      // 全碼匹配長度積分
      bool is_normal_spelling = props->type == kNormalSpelling;
      double delta_quality_len =
          (is_normal_spelling ? 1.0 : 0.0) * (end_pos - current_pos);
      state->quality_len.push_back(state->quality_len.back() +
                                   delta_quality_len);
      BOOST_SCOPE_EXIT((&state)) {
        state->credibility.pop_back();
        state->quality_len.pop_back();
      }
      BOOST_SCOPE_EXIT_END
      DLOG(INFO) << "edge: [" << current_pos << ", " << end_pos << ")";
      if (prefix != state->key) {  // 'a b c |d ' > 'a b c \tabracadabra'
        DLOG(INFO) << "forward scanning for '" << prefix << "'.";
        if (!state->ForwardScan(prefix))  // reached the end of db
          continue;
      }
      while (state->IsExactMatch(prefix)) {  // 'b |e ' vs. 'b e \tBe'
        DLOG(INFO) << "match found for '" << prefix << "'.";
        state->RecruitEntry(end_pos);
        if (!state->NextEntry())  // reached the end of db
          break;
      }
      auto next_index = syll_graph.indices.find(end_pos);
      if (next_index == syll_graph.indices.end()) {
        // reached the end of input, predict word if requested
        if (state->predict_word_from_depth != 0 &&
            state->depth() >= state->predict_word_from_depth) {
          while (state->IsPrefixMatch(prefix)) {
            DLOG(INFO) << "prefix match found for '" << prefix << "'.";
            if (syllabary_.empty()) {
              Syllabary syllabary;
              if (!table_->GetSyllabary(&syllabary)) {
                LOG(ERROR) << "failed to get syllabary for user dict: "
                           << name();
                break;
              }
              SyllableId syllable_id = 0;
              for (auto s = syllabary.begin(); s != syllabary.end(); ++s) {
                syllabary_[*s] = syllable_id++;
              }
            }
            state->RecruitEntry(end_pos, &syllabary_);
            if (!state->NextEntry())  // reached the end of db
              break;
          }
        }
      } else {
        // the caller can limit the number of syllables to look up
        if ((!state->depth_limit || state->depth() < state->depth_limit) &&
            state->IsPrefixMatch(prefix)) {  // 'b |e ' vs. 'b e f \tBefore'
          DfsLookup(syll_graph, end_pos, prefix, state);
        }
      }
    }
    if (!state->IsPrefixMatch(current_prefix))  // 'b |' vs. 'g o \tGo'
      return;
    // 'b |e ' vs. 'b y \tBy'
  }
}

// Build sorted cache from DB at load time.
bool UserDictionary::BuildCache() {
  cache_built_ = false;
  cache_.clear();
  cache_blob_.clear();
  auto accessor = db_->Query("");
  if (!accessor || (!accessor->Jump(" ") && !accessor->exhausted()))
    return false;
  struct CacheEntryRecord {
    size_t code_off;
    size_t code_len;
    size_t text_off;
    size_t text_len;
    double dee;
    int commits;
    TickCount tick;
  };
  vector<CacheEntryRecord> records;
  string key, value;
  while (accessor->GetNextRecord(&key, &value)) {
    size_t tab = key.find('\t');
    if (tab == string::npos)
      continue;
    UserDbValue v;
    if (!v.Unpack(value))
      continue;
    if (v.commits < 0)
      continue;
    CacheEntryRecord rec;
    rec.code_off = cache_blob_.size();
    rec.code_len = tab;
    cache_blob_.append(key.data(), tab);
    rec.text_off = cache_blob_.size();
    rec.text_len = key.size() - tab - 1;
    cache_blob_.append(key.data() + tab + 1, key.size() - tab - 1);
    rec.dee = v.dee;
    rec.commits = v.commits;
    rec.tick = v.tick;
    records.push_back(rec);
  }
  // views are only constructed after cache_blob_ is fully built, so they are
  // not invalidated by any further reallocation.
  cache_.reserve(records.size());
  std::string_view blob(cache_blob_);
  for (const auto& rec : records) {
    cache_.push_back({blob.substr(rec.code_off, rec.code_len),
                      blob.substr(rec.text_off, rec.text_len), rec.dee,
                      rec.commits, rec.tick});
  }
  sort(cache_.begin(), cache_.end(),
       [](const CacheEntry& a, const CacheEntry& b) {
         if (a.code != b.code)
           return a.code < b.code;
         return a.text < b.text;
       });
  auto transactional = As<Transactional>(db_);
  if (!transactional || !transactional->in_transaction())
    pending_.clear();
  cache_built_tick_ = tick_;
  cache_built_ = true;
  BuildTrie();
  LOG(INFO) << "user dict cache rebuilt: " << cache_.size() << " entries, "
            << cache_blob_.size() << " bytes";
  return true;
}

bool UserDictionary::Reload() {
  if (!FetchTickCount())
    return false;
#if RIME_USER_DICT_CACHE_ENABLED
  return BuildCache();
#else
  return true;
#endif
}

bool UserDictionary::starts_with(std::string_view s,
                                 const string& prefix) const {
  return s.size() >= prefix.size() &&
         equal(prefix.begin(), prefix.end(), s.begin());
}

void UserDictionary::RecruitCacheEntry(const CacheEntry& entry,
                                       size_t end_pos,
                                       const Code& code,
                                       TickCount present_tick,
                                       double credibility,
                                       double quality_len,
                                       hash_map<int, DictEntryList>* result) {
  if (end_pos < skip_end_below_)
    return;
  auto e = New<DictEntry>();
  e->text = entry.text;
  e->commit_count = entry.commits;
  e->code = code;
  double dee = entry.dee;
  if (entry.tick < present_tick)
    dee = algo::formula_d(0, (double)present_tick, dee, (double)entry.tick);
  double weight = algo::formula_p(0, (double)entry.commits / present_tick,
                                  (double)present_tick, dee);
  e->weight = log(weight > 0 ? weight : DBL_EPSILON) + credibility;
  e->quality_len = quality_len;
  (*result)[end_pos].push_back(e);
}

void UserDictionary::RecruitPredictiveEntry(
    const CacheEntry& entry,
    size_t end_pos,
    size_t matching_code_size,
    TickCount present_tick,
    double credibility,
    double quality_len,
    hash_map<int, DictEntryList>* result) {
  if (end_pos < skip_end_below_)
    return;
  // Build numeric code from entry's string code
  vector<string> syllables = strings::split(std::string(entry.code), " ",
                                            strings::SplitBehavior::SkipToken);
  Code numeric_code;
  numeric_code.reserve(syllables.size());
  for (const auto& s : syllables) {
    auto found = syllabary_.find(s);
    if (found == syllabary_.end()) {
      LOG(ERROR) << "failed to recruit predictive entry '" << entry.text
                 << "', unrecognized syllable: " << s;
      return;
    }
    numeric_code.push_back(found->second);
  }

  // Recruit with the numeric code
  RecruitCacheEntry(entry, end_pos, numeric_code, present_tick, credibility,
                    quality_len, result);
  // Set matching_code_size for predictive entries
  (*result)[end_pos].back()->matching_code_size = matching_code_size;
}

// ===== 待写入词条索引 =====
//
// 已提交的词条先进 pending_，攒到一千条才并进 cache_。CacheLookup 原先在
// 每个图节点上把 pending_ 整表扫两遍（"有没有同码的新词""有没有更长的"），
// 每次都是逐条字符串比较——正常使用时 pending_ 里有几百上千条，这一项占
// 了长句逐键时间的一半以上，是"用着用着变慢"的主因。
//
// 这里给 pending_ 建两样东西：按码分桶（同码的新词一步取到）和升序码表
// （"有没有更长的"二分一次）。按 pending_ 的条数/桶数没变就复用，变了
// （新提交、清空、扩容）才重建。items 与 pending_ 的遍历顺序一致，所以
// "按码取出的那批"与原先逐条扫表得到的序列同序，招募顺序不变。
const UserDictionary::PendingIndex& UserDictionary::PendingIndexSnapshot() {
  if (pending_index_.indexed_size == pending_.size() &&
      pending_index_.indexed_buckets == pending_.bucket_count() &&
      (pending_.empty() ? pending_index_.items.empty()
                        : !pending_index_.items.empty())) {
    return pending_index_;
  }
  PendingIndex fresh;
  fresh.items.reserve(pending_.size());
  fresh.codes.reserve(pending_.size());
  for (const auto& kv : pending_) {
    const size_t idx = fresh.items.size();
    fresh.items.push_back(&kv.second);
    fresh.by_code[kv.first.substr(0, kv.first.find('\t'))].push_back(idx);
    fresh.codes.push_back(fresh.items.back()->code);
  }
  std::sort(fresh.codes.begin(), fresh.codes.end());
  fresh.codes.erase(std::unique(fresh.codes.begin(), fresh.codes.end()),
                    fresh.codes.end());
  fresh.indexed_size = pending_.size();
  fresh.indexed_buckets = pending_.bucket_count();
  pending_index_ = std::move(fresh);
  return pending_index_;
}

// ===== 用户词条音节前缀树 =====
//
// cache_ 按码串排好序后，"以某条音节路径为前缀的词条"是一段连续区间。把
// 每条路径的区间 [lo, hi) 记成一棵前缀树，查找时沿图上的音节一步步下行，
// 一步就定位到区间；走不通的路径直接跳过，不用再对整个 cache_ 二分。
//
// 码串每个音节后都带一个空格，所以"字符串前缀"就是"整音节前缀"，前缀树
// 与原先的二分+前缀比较语义一致：区间里的词条恰好就是码串以该路径开头的
// 那些词条，并且顺序相同。
void UserDictionary::BuildTrie() {
  trie_.clear();
  trie_valid_ = false;
  if (!table_)
    return;
  // 音节名 -> id 直接问词典（AppendSyllable 用的正是同一张表，两边必然对得上）。
  hash_map<string, SyllableId> name_to_id;
  for (SyllableId id = 0;; ++id) {
    const string name = table_->GetSyllableById(id);
    if (name.empty())
      break;
    name_to_id[name] = id;
  }

  trie_.emplace_back();  // 根
  // self 节点对应的区间 [lo, hi)：全部词条的码都以 off 字节处为止的前缀开头。
  std::function<void(int32_t, size_t, size_t, size_t)> build =
      [&](int32_t self, size_t lo, size_t hi, size_t off) {
        TrieNode node;
        node.lo = lo;
        node.hi = hi;
        // 码长正好是 off 的词条就是"恰好等于这条路径"的那些，排序上排在最前。
        size_t k = lo;
        while (k < hi && cache_[k].code.size() <= off)
          ++k;
        size_t i = k;
        while (i < hi) {
          size_t t1 = off;
          while (t1 < cache_[i].code.size() && cache_[i].code[t1] != ' ')
            ++t1;
          const std::string_view token = cache_[i].code.substr(off, t1 - off);
          size_t j = i + 1;
          while (j < hi && cache_[j].code.size() > t1 &&
                 cache_[j].code[t1] == ' ' &&
                 cache_[j].code.compare(off, t1 - off, token) == 0) {
            ++j;
          }
          auto id = name_to_id.find(std::string(token));
          node.ids.push_back(id != name_to_id.end() ? id->second : -1);
          const int32_t child = static_cast<int32_t>(trie_.size());
          trie_.emplace_back();
          node.children.push_back(child);
          build(child, i, j, t1 + 1);
          i = j;
        }
        // 子节点按 id 升序排好供二分（区间是按码串顺序切的，与 id 顺序无关）。
        vector<std::pair<SyllableId, int32_t>> by_id;
        by_id.reserve(node.ids.size());
        for (size_t c = 0; c < node.ids.size(); ++c)
          by_id.emplace_back(node.ids[c], node.children[c]);
        std::sort(by_id.begin(), by_id.end());
        for (size_t c = 0; c < by_id.size(); ++c) {
          node.ids[c] = by_id[c].first;
          node.children[c] = by_id[c].second;
        }
        trie_[self] = std::move(node);
      };
  build(0, 0, cache_.size(), 0);
  trie_valid_ = true;
}

int32_t UserDictionary::TrieChild(int32_t node, SyllableId id) const {
  if (node < 0 || static_cast<size_t>(node) >= trie_.size())
    return -1;
  const auto& ids = trie_[node].ids;
  auto it = std::lower_bound(ids.begin(), ids.end(), id);
  if (it == ids.end() || *it != id)
    return -1;
  return trie_[node].children[it - ids.begin()];
}

// CacheLookup 用的定位：child >= 0 时就是 child 区间起点（= 第一个码 >= prefix
// 的词条）；没有子节点时给父区间终点，后面的"等于/以 prefix 开头"判断自然
// 全部落空（区间外第一条码不以父路径开头，更不会以 prefix 开头）。
std::vector<UserDictionary::CacheEntry>::iterator UserDictionary::LowerBoundByTrie(
    int32_t child,
    int32_t parent) {
  const size_t at = child >= 0 ? trie_[child].lo
                  : parent >= 0 ? trie_[parent].hi
                                : cache_.size();
  return cache_.begin() + at;
}

// 调试核对开关：RIME_VERIFY_USER_TRIE=1 时每次定位都与真正的二分比一次。
bool user_trie_verify() {
  static const bool enabled = [] {
    const char* v = std::getenv("RIME_VERIFY_USER_TRIE");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return enabled;
}

// CacheLookup replaces DfsLookup when cache is available.
// Instead of ForwardScan (DB jump) for each prefix, it binary-searches
// the sorted cache_ array — O(log N) instead of O(DB_I/O) per prefix.
void UserDictionary::CacheLookup(const SyllableGraph& syll_graph,
                                 size_t current_pos,
                                 const string& current_prefix,
                                 DfsState* state) {
  auto index = syll_graph.indices.find(current_pos);
  if (index == syll_graph.indices.end())
    return;
  const size_t prefix_len = state->code_prefix.size();
  struct PrefixRestore {
    string& prefix;
    size_t len;
    ~PrefixRestore() { prefix.resize(len); }
  } prefix_restore{state->code_prefix, prefix_len};
  string& prefix = state->code_prefix;
  const int32_t parent_node = trie_valid_ ? state->trie_path.back() : -1;
  for (const auto& spelling : index->second) {
    state->code.push_back(spelling.first);
    const int32_t child = TrieChild(parent_node, spelling.first);
    if (!AppendSyllable(spelling.first, &prefix)) {
      prefix.resize(prefix_len);
      state->code.pop_back();
      continue;
    }
    for (size_t i = 0; i < spelling.second.size(); ++i) {
      auto props = spelling.second[i];
      if (i > 0 && props->type >= kAbbreviation)
        continue;
      size_t end_pos = props->end_pos;
      state->credibility.push_back(state->credibility.back() +
                                   props->credibility);
      state->quality_len.push_back(
          state->quality_len.back() +
          (props->type == kNormalSpelling ? 1.0 : 0.0) *
              (end_pos - current_pos));

      // cache_ 里第一个码 >= prefix 的位置：有前缀树就直接取区间起点，
      // 没有才二分。后面的逐项比较照旧，所以两种走法结果相同。
      auto it = trie_valid_ ? LowerBoundByTrie(child, parent_node)
                            : lower_bound(cache_.begin(), cache_.end(), prefix,
                                          [](const CacheEntry& e, const string& p) {
                                            return e.code < p;
                                          });
      if (user_trie_verify() && !trie_valid_ && !cache_.empty()) {
        LOG(ERROR) << "user trie not built (cache entries=" << cache_.size()
                   << ")";
      }
      if (user_trie_verify()) {
        auto ref = lower_bound(cache_.begin(), cache_.end(), prefix,
                               [](const CacheEntry& e, const string& p) {
                                 return e.code < p;
                               });
        if (ref != it)
          LOG(ERROR) << "user trie lookup mismatch at '" << prefix << "'";
      }

      // Helper lambda to reduce repeated parameters
      auto recruit = [&](const CacheEntry& entry) {
        RecruitCacheEntry(entry, end_pos, state->code, state->present_tick,
                          state->credibility.back(), state->quality_len.back(),
                          &state->query_result);
      };

      // collect exact-matching entries (code == prefix)
      hash_set<std::string_view> seen;
      if (!pending_.empty()) {
        // pending_ holds uncommitted writes; check each entry for overrides
        while (it != cache_.end() && it->code == prefix) {
          bool overridden = false;
          auto pit = pending_.find(prefix + '\t' + std::string(it->text));
          if (pit != pending_.end()) {
            const auto& p = pit->second;
            if (p.type == PendingUpdate::kDelete) {
              overridden = true;
            } else {
              // use updated entry from pending
              recruit({p.code, p.text, p.dee, p.commits, p.tick});
              seen.insert(p.text);
              overridden = true;
            }
          }
          if (!overridden) {
            recruit(*it);
            seen.insert(it->text);
          }
          ++it;
        }
      } else {
        // fast path: no uncommitted writes; cache_ is authoritative
        while (it != cache_.end() && it->code == prefix) {
          recruit(*it);
          ++it;
        }
      }
      // add new entries from pending_ that aren't in cache
      if (!pending_.empty()) {
        const PendingIndex& pidx = PendingIndexSnapshot();
        auto own = pidx.by_code.find(prefix);
        if (own != pidx.by_code.end()) {
          for (size_t idx : own->second) {
            const auto& p = *pidx.items[idx];
            if ((p.type == PendingUpdate::kAdd ||
                 p.type == PendingUpdate::kUpdate) &&
                seen.find(p.text) == seen.end()) {
              recruit({p.code, p.text, p.dee, p.commits, p.tick});
            }
          }
        }
      }

      // recurse if longer codes exist (match or pending)
      bool has_longer = (it != cache_.end() && starts_with(it->code, prefix));
      if (!has_longer && !pending_.empty()) {
        const PendingIndex& pidx = PendingIndexSnapshot();
        auto ci = std::lower_bound(pidx.codes.begin(), pidx.codes.end(), prefix);
        if (ci != pidx.codes.end() && *ci == prefix)
          ++ci;  // 等于 prefix 的不算"更长"
        has_longer = ci != pidx.codes.end() && starts_with(*ci, prefix);
      }
      auto next_index = syll_graph.indices.find(end_pos);
      if (has_longer && next_index != syll_graph.indices.end() &&
          (!state->depth_limit || state->depth() < state->depth_limit)) {
        state->trie_path.push_back(child);
        CacheLookup(syll_graph, end_pos, prefix, state);
        state->trie_path.pop_back();
      }
      // predict word at end of input
      if (next_index == syll_graph.indices.end() &&
          state->predict_word_from_depth != 0 &&
          state->depth() >= state->predict_word_from_depth) {
        if (syllabary_.empty()) {
          Syllabary raw;
          if (!table_->GetSyllabary(&raw)) {
            LOG(ERROR) << "failed to get syllabary for user dict: " << name();
          } else {
            SyllableId sid = 0;
            for (auto s = raw.begin(); s != raw.end(); ++s) {
              syllabary_[*s] = sid++;
            }
          }
        }
        if (!syllabary_.empty()) {
          // Helper lambda for predictive entries
          auto recruit_pred = [&](const CacheEntry& entry) {
            RecruitPredictiveEntry(
                entry, end_pos, state->depth(), state->present_tick,
                state->credibility.back(), state->quality_len.back(),
                &state->query_result);
          };

          // predictive entries from cache (longer codes only)
          auto pred = trie_valid_ ? LowerBoundByTrie(child, parent_node)
                                  : lower_bound(cache_.begin(), cache_.end(), prefix,
                                                [](const CacheEntry& e, const string& p) {
                                                  return e.code < p;
                                                });
          if (user_trie_verify()) {
            auto ref = lower_bound(cache_.begin(), cache_.end(), prefix,
                                   [](const CacheEntry& e, const string& p) {
                                     return e.code < p;
                                   });
            if (ref != pred)
              LOG(ERROR) << "user trie predictive lookup mismatch at '" << prefix
                         << "'";
          }
          while (pred != cache_.end() && pred->code == prefix)
            ++pred;
          hash_set<std::string_view> seen_pred;
          if (!pending_.empty()) {
            // pending_ holds uncommitted writes; check each entry for overrides
            while (pred != cache_.end() && starts_with(pred->code, prefix)) {
              bool overridden = false;
              auto pit = pending_.find(std::string(pred->code) + '\t' +
                                       std::string(pred->text));
              if (pit != pending_.end()) {
                const auto& p = pit->second;
                if (p.type == PendingUpdate::kDelete) {
                  overridden = true;
                } else {
                  recruit_pred({p.code, p.text, p.dee, p.commits, p.tick});
                  seen_pred.insert(p.text);
                  overridden = true;
                }
              }
              if (!overridden) {
                recruit_pred(*pred);
                seen_pred.insert(pred->text);
              }
              ++pred;
            }
          } else {
            // fast path: no uncommitted writes; cache_ is authoritative
            while (pred != cache_.end() && starts_with(pred->code, prefix)) {
              recruit_pred(*pred);
              ++pred;
            }
          }
          // predictive entries from pending_ not yet in cache
          if (!pending_.empty()) {
            const PendingIndex& pidx = PendingIndexSnapshot();
            // 码以 prefix 开头的那些，按 pending_ 的遍历顺序补招（与逐条扫表同序）。
            vector<size_t> matched;
            for (auto ci = std::lower_bound(pidx.codes.begin(), pidx.codes.end(),
                                            prefix);
                 ci != pidx.codes.end() && starts_with(*ci, prefix); ++ci) {
              if (*ci == prefix)
                continue;
              const auto& idxs = pidx.by_code.find(*ci)->second;
              matched.insert(matched.end(), idxs.begin(), idxs.end());
            }
            std::sort(matched.begin(), matched.end());
            for (size_t idx : matched) {
              const auto& p = *pidx.items[idx];
              if (seen_pred.find(p.text) == seen_pred.end() &&
                  p.type != PendingUpdate::kDelete) {
                recruit_pred({p.code, p.text, p.dee, p.commits, p.tick});
              }
            }
          }
        }
      }

      state->credibility.pop_back();
      state->quality_len.pop_back();
    }
    prefix.resize(prefix_len);
    state->code.pop_back();
  }
}

static an<UserDictEntryCollector> collect(
    hash_map<int, DictEntryList>* source) {
  auto result = New<UserDictEntryCollector>();
  for (auto& x : *source) {
    (*result)[x.first].SetEntries(std::move(x.second));
  }
  return result;
}

an<UserDictEntryCollector> UserDictionary::Lookup(
    const SyllableGraph& syll_graph,
    size_t start_pos,
    size_t depth_limit,
    size_t predict_word_from_depth,
    double initial_credibility,
    size_t skip_end_below) {
  if (!table_ || !prism_ || !loaded() ||
      start_pos >= syll_graph.interpreted_length)
    return nullptr;
  skip_end_below_ = skip_end_below;
  struct SkipReset {
    UserDictionary* self;
    ~SkipReset() { self->skip_end_below_ = 0; }
  } skip_reset{this};
  DfsState state;
  state.depth_limit = depth_limit;
  state.predict_word_from_depth = predict_word_from_depth;
  FetchTickCount();
  state.present_tick = tick_ + 1;
  state.credibility.push_back(initial_credibility);
  state.quality_len.push_back(0.0);
  string prefix;
  state.trie_path.push_back(0);
#if RIME_USER_DICT_CACHE_ENABLED
  // Refresh when another UserDictionary instance changed the shared DB.
  if (!cache_built_ || cache_built_tick_ != tick_) {
    BuildCache();
  }
  if (cache_built_) {
    CacheLookup(syll_graph, start_pos, prefix, &state);
  } else {
    // CacheLookup does not need the DB accessor; only DfsLookup scans the DB.
    state.accessor = db_->Query("");
    state.accessor->Jump(" ");  // skip metadata
    DfsLookup(syll_graph, start_pos, prefix, &state);
  }
#else
  state.accessor = db_->Query("");
  state.accessor->Jump(" ");  // skip metadata
  DfsLookup(syll_graph, start_pos, prefix, &state);
#endif
  if (state.query_result.empty())
    return nullptr;
  // sort each group of homophones by weight
  for (auto& v : state.query_result) {
    auto& entries = v.second;
    entries.Sort();
    if (state.predict_word_from_depth) {
      if (!entries.empty() && entries.front()->IsPredictiveMatch()) {
        DLOG(INFO) << "front entry is predictive match: "
                   << entries.front()->text;
        auto found =
            std::find_if(entries.begin(), entries.end(),
                         [](const auto& e) { return e->IsExactMatch(); });
        if (found != entries.end()) {
          DLOG(INFO) << "rotating exact match entry to front: "
                     << (*found)->text;
          std::rotate(entries.begin(), found, found + 1);
        }
      }
    }
  }
  return collect(&state.query_result);
}

size_t UserDictionary::LookupWords(UserDictEntryIterator* result,
                                   const string& input,
                                   bool predictive,
                                   size_t limit,
                                   string* resume_key) {
  TickCount present_tick = tick_ + 1;
  size_t len = input.length();
  size_t start = result->cache_size();
  size_t count = 0;
  size_t exact_match_count = 0;
  const string kEnd = "\xff";
  string key;
  string value;
  string full_code;
  auto accessor = db_->Query(input);
  if (!accessor || accessor->exhausted()) {
    if (resume_key)
      *resume_key = kEnd;
    return 0;
  }
  if (resume_key && !resume_key->empty()) {
    if (!accessor->Jump(*resume_key) ||
        !accessor->GetNextRecord(&key, &value)) {
      *resume_key = kEnd;
      return 0;
    }
    DLOG(INFO) << "resume lookup after: " << key;
  }
  string last_key(key);
  while (accessor->GetNextRecord(&key, &value)) {
    DLOG(INFO) << "key : " << key << ", value: " << value;
    bool is_exact_match = (len < key.length() && key[len] == ' ');
    if (!is_exact_match && !predictive) {
      key = last_key;
      break;
    }
    last_key = key;
    auto e = CreateDictEntry(key, value, present_tick, 1.0, len, &full_code);
    if (!e)
      continue;
    e->custom_code = full_code;
    boost::trim_right(full_code);  // remove trailing space a user dict key has
    if (full_code.length() > len) {
      e->comment = "~" + full_code.substr(len);
      e->remaining_code_length = full_code.length() - len;
    }
    result->Add(std::move(e));
    ++count;
    if (is_exact_match)
      ++exact_match_count;
    else if (limit && count >= limit)
      break;
  }
  if (exact_match_count > 0) {
    result->SortRange(start, exact_match_count);
  }
  if (resume_key) {
    *resume_key = key;
    DLOG(INFO) << "resume key reset to: " << *resume_key;
  }
  return count;
}

bool UserDictionary::UpdateEntry(const DictEntry& entry, int commits) {
  return UpdateEntry(entry, commits, "");
}

bool UserDictionary::UpdateEntry(const DictEntry& entry,
                                 int commits,
                                 const string& new_entry_prefix) {
  string code_str(entry.custom_code);
  if (code_str.empty()) {
    if (!TranslateCodeToString(entry.code, &code_str))
      return false;
  } else if (code_str.back() != ' ') {
    code_str += ' ';
  }
  string key(code_str + '\t' + entry.text);
#if RIME_USER_DICT_CACHE_ENABLED
  string code_key(code_str);
#endif
  string value;
  UserDbValue v;
  TickCount previous_tick = tick_;
  bool existed = db_->Fetch(key, &value);
#if RIME_USER_DICT_CACHE_ENABLED
  auto pending = pending_.find(key);
  if (pending != pending_.end()) {
    const auto& p = pending->second;
    v.dee = p.dee;
    v.commits = p.commits;
    v.tick = p.tick;
    existed = true;
  } else
#endif
      if (existed) {
    v.Unpack(value);
  }
  if (existed) {
    if (v.tick > tick_) {
      v.tick = tick_;  // fix abnormal timestamp
    }
  } else if (!new_entry_prefix.empty()) {
    key.insert(0, new_entry_prefix);
#if RIME_USER_DICT_CACHE_ENABLED
    code_key = key.substr(0, key.find('\t'));
#endif
  }
  // Every update changes the stored value, including dee-only updates.
  bool advance_tick = true;
  if (advance_tick)
    ++tick_;
  if (commits > 0) {
    if (v.commits < 0)
      v.commits = -v.commits;  // revive a deleted item
    v.commits += commits;
    v.dee = algo::formula_d(commits, (double)tick_, v.dee, (double)v.tick);
  } else if (commits == 0) {
    const double k = 0.1;
    v.dee = algo::formula_d(k, (double)tick_, v.dee, (double)v.tick);
  } else if (commits < 0) {  // mark as deleted
    v.commits = (std::min)(-1, -v.commits);
    v.dee = algo::formula_d(0.0, (double)tick_, v.dee, (double)v.tick);
  }
  v.tick = tick_;
  if (!db_->Update(key, v.Pack())) {
    tick_ = previous_tick;
    return false;
  }
  if (advance_tick && !db_->MetaUpdate("/tick", std::to_string(tick_))) {
    tick_ = previous_tick;
    cache_built_ = false;
    return false;
  }

#if RIME_USER_DICT_CACHE_ENABLED
  // track change in pending_ for cache consistency
  PendingUpdate pu;
  pu.code = code_key;
  pu.text = entry.text;
  pu.dee = v.dee;
  pu.commits = v.commits;
  pu.tick = v.tick;
  if (v.commits < 0) {
    pu.type = PendingUpdate::kDelete;
  } else if (!existed) {
    pu.type = PendingUpdate::kAdd;
  } else {
    pu.type = PendingUpdate::kUpdate;
  }
  // replace any existing pending update for the same key
  auto it = pending_.find(pu.code + '\t' + pu.text);
  if (it != pending_.end()) {
    it->second = pu;
  } else {
    pending_[pu.code + '\t' + pu.text] = pu;
  }
  // periodically rebuild cache if pending_ grows too large
  auto transactional = As<Transactional>(db_);
  if (pending_.size() > 1000 &&
      (!transactional || !transactional->in_transaction()))
    BuildCache();
  else if (cache_built_)
    cache_built_tick_ = tick_;
#endif
  return true;
}

bool UserDictionary::UpdateTickCount(TickCount increment) {
  try {
    TickCount next_tick = tick_ + increment;
    if (!db_->MetaUpdate("/tick", std::to_string(next_tick)))
      return false;
    tick_ = next_tick;
    if (cache_built_)
      cache_built_tick_ = tick_;
    return true;
  } catch (...) {
    return false;
  }
}

bool UserDictionary::Initialize() {
  return db_->MetaUpdate("/tick", "0");
}

bool UserDictionary::FetchTickCount() {
  auto transactional = As<Transactional>(db_);
  if (transactional && transactional->in_transaction())
    return true;
  string value;
  try {
    // an earlier version mistakenly wrote tick count into an empty key
    if (!db_->MetaFetch("/tick", &value) && !db_->Fetch("", &value))
      return false;
    tick_ = std::stoul(value);
    return true;
  } catch (...) {
    // tick_ = 0;
    return false;
  }
}

bool UserDictionary::NewTransaction() {
  auto db = As<Transactional>(db_);
  if (!db)
    return false;
  CommitPendingTransaction();
  transaction_time_ = time(NULL);
  return db->BeginTransaction();
}

bool UserDictionary::RevertRecentTransaction() {
  auto db = As<Transactional>(db_);
  if (!db || !db->in_transaction())
    return false;
  if (time(NULL) - transaction_time_ > 3 /*seconds*/)
    return false;
  if (!db->AbortTransaction())
    return false;
  // DB was rolled back; pending_ and cache_ are now inconsistent
  pending_.clear();
#if RIME_USER_DICT_CACHE_ENABLED
  cache_built_ = false;
#endif
  FetchTickCount();
  return true;
}

bool UserDictionary::CommitPendingTransaction() {
  auto db = As<Transactional>(db_);
  if (db && db->in_transaction()) {
    bool committed = db->CommitTransaction();
    if (!committed && !db->in_transaction()) {
      pending_.clear();
      cache_built_ = false;
      FetchTickCount();
    }
    return committed;
  }
  return false;
}

// 往 result 末尾追加一个音节的拼写（后带空格，与 TranslateCodeToString 同形）。
bool UserDictionary::AppendSyllable(SyllableId syllable_id, string* result) {
  if (!table_ || !result)
    return false;
  auto found = rev_syllabary_.find(syllable_id);
  if (found == rev_syllabary_.end())
    found = rev_syllabary_.emplace(
        syllable_id, table_->GetSyllableById(syllable_id)).first;
  if (found->second.empty()) {
    LOG(ERROR) << "Error translating syllable_id '" << syllable_id << "'.";
    return false;
  }
  result->append(found->second);
  result->push_back(' ');
  return true;
}

bool UserDictionary::TranslateCodeToString(const Code& code, string* result) {
  if (!table_ || !result)
    return false;
  result->clear();
  for (const SyllableId& syllable_id : code) {
    string spelling = rev_syllabary_.count(syllable_id)
                          ? rev_syllabary_[syllable_id]
                          : (rev_syllabary_[syllable_id] =
                                 table_->GetSyllableById(syllable_id));
    if (spelling.empty()) {
      LOG(ERROR) << "Error translating syllable_id '" << syllable_id << "'.";
      result->clear();
      return false;
    }
    *result += spelling;
    *result += ' ';
  }
  return true;
}

// Corresponds to log2(1/T)*200*ln(2) ticks.
constexpr double kDiscardThreshold = 1e-200;

an<DictEntry> UserDictionary::CreateDictEntry(const string& key,
                                              const string& value,
                                              TickCount present_tick,
                                              double credibility,
                                              double quality_len,
                                              string* full_code) {
  an<DictEntry> e;
  size_t separator_pos = key.find('\t');
  if (separator_pos == string::npos)
    return e;
  UserDbValue v;
  if (!v.Unpack(value))
    return e;
  if (v.commits < 0)  // deleted entry
    return e;
  if (v.tick < present_tick)
    v.dee = algo::formula_d(0, (double)present_tick, v.dee, (double)v.tick);
  // tick==0: table/stabledb phrases (custom_phrase.txt etc.) never entered
  // userdb decay. Discard only aged user-history entries.
  if (v.tick != 0 && v.dee <= kDiscardThreshold)
    return e;
  // create!
  e = New<DictEntry>();
  e->text = key.substr(separator_pos + 1);
  e->commit_count = v.commits;
  // TODO: argument s not defined...
  double weight = algo::formula_p(0, (double)v.commits / present_tick,
                                  (double)present_tick, v.dee);
  e->weight = log(weight > 0 ? weight : DBL_EPSILON) + credibility;
  e->quality_len = quality_len;
  if (full_code) {
    *full_code = key.substr(0, separator_pos);
  }
  DLOG(INFO) << "text = '" << e->text << "', code_len = " << e->code.size()
             << ", weight = " << e->weight
             << ", quality_len = " << e->quality_len
             << ", commit_count = " << e->commit_count
             << ", present_tick = " << present_tick;
  return e;
}

// UserDictionaryComponent members

UserDictionaryComponent::UserDictionaryComponent() {}

UserDictionary* UserDictionaryComponent::Create(const string& dict_name,
                                                const string& db_class) {
  auto db = db_pool_[dict_name].lock();
  if (!db) {
    auto component = Db::Require(db_class);
    if (!component) {
      LOG(ERROR) << "undefined db class '" << db_class << "'.";
      return NULL;
    }
    db.reset(component->Create(dict_name));
    db_pool_[dict_name] = db;
  }
  return new UserDictionary(dict_name, db);
}

UserDictionary* UserDictionaryComponent::Create(const Ticket& ticket) {
  if (!ticket.schema)
    return NULL;
  Config* config = ticket.schema->config();
  bool enable_user_dict = true;
  config->GetBool(ticket.name_space + "/enable_user_dict", &enable_user_dict);
  if (!enable_user_dict)
    return NULL;
  string dict_name;
  if (config->GetString(ticket.name_space + "/user_dict", &dict_name)) {
    // user specified name
  } else if (config->GetString(ticket.name_space + "/dictionary", &dict_name)) {
    // {dictionary: luna_pinyin.extra} implies {user_dict: luna_pinyin}
    dict_name = Language::get_language_component(dict_name);
  } else {
    LOG(ERROR) << ticket.name_space << "/dictionary not specified in schema '"
               << ticket.schema->schema_id() << "'.";
    return NULL;
  }
  string db_class("userdb");
  if (config->GetString(ticket.name_space + "/db_class", &db_class)) {
    // user specified db class
  }
  // obtain userdb object
  return Create(dict_name, db_class);
}

}  // namespace rime
