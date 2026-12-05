//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-01 GONG Chen <chen.sst@gmail.com>
//

#ifndef RIME_TABLE_H_
#define RIME_TABLE_H_

#include <cstring>
#include <functional>
#include <rime/common.h>
#include <rime/dict/compact_entries.h>
#include <rime/dict/mapped_file.h>
#include <rime/dict/vocabulary.h>
#include <rime/dict/string_table.h>

#define RIME_TABLE_UNION(U, V, A, a, B, b)                           \
  struct U {                                                         \
    V value;                                                         \
    const A& a() const { return *reinterpret_cast<const A*>(this); } \
    const B& b() const { return *reinterpret_cast<const B*>(this); } \
    A& a() { return *reinterpret_cast<A*>(this); }                   \
    B& b() { return *reinterpret_cast<B*>(this); }                   \
  }

namespace rime {

namespace table {

// union StringType {
//   String str;
//   StringId str_id;
// };
RIME_TABLE_UNION(StringType, int32_t, String, str, StringId, str_id);

using Syllabary = Array<StringType>;

using Code = List<SyllableId>;

using Weight = float;

struct Entry {
  StringType text;
  Weight weight;
};

struct LongEntry {
  Code extra_code;
  Entry entry;
};

struct PhraseIndex;

struct HeadIndexNode {
  List<Entry> entries;
  OffsetPtr<PhraseIndex> next_level;
};

using HeadIndex = Array<HeadIndexNode>;

struct TrunkIndexNode {
  SyllableId key;
  List<Entry> entries;
  OffsetPtr<PhraseIndex> next_level;
};

using TrunkIndex = Array<TrunkIndexNode>;

using TailIndex = Array<LongEntry>;

// union PhraseIndex {
//   TrunkIndex trunk;
//   TailIndex tail;
// };
RIME_TABLE_UNION(PhraseIndex, Array<char>, TrunkIndex, trunk, TailIndex, tail);

using Index = HeadIndex;

struct Metadata {
  static const int kFormatMaxLength = 32;
  char format[kFormatMaxLength];
  uint32_t dict_file_checksum;
  uint32_t num_syllables;
  uint32_t num_entries;
  OffsetPtr<Syllabary> syllabary;
  OffsetPtr<Index> index;
  // v2
  int32_t reserved_1;
  int32_t reserved_2;
  OffsetPtr<char> string_table;
  uint32_t string_table_size;
};

}  // namespace table

// 查询结果的一段词条。索引码（最多 kIndexCodeMaxLength 个音节）就地存放，
// 不占堆——组句时每键要复制上万次，堆分配曾是逐键开销的大头之一。
class TableAccessor {
 public:
  static const size_t kMaxIndexCode = Code::kIndexCodeMaxLength;

  TableAccessor() = default;
  TableAccessor(const SyllableId* index_code,
                size_t index_code_size,
                const List<table::Entry>* entries,
                double credibility = 0.0,
                double quality_len = 0.0);
  TableAccessor(const SyllableId* index_code,
                size_t index_code_size,
                const Array<table::Entry>* entries,
                double credibility = 0.0,
                double quality_len = 0.0);
  TableAccessor(const SyllableId* index_code,
                size_t index_code_size,
                const table::TailIndex* code_map,
                double credibility = 0.0,
                double quality_len = 0.0);

  RIME_DLL bool Next();

  RIME_DLL bool exhausted() const;
  RIME_DLL size_t remaining() const;
  RIME_DLL const table::Entry* entry() const;
  RIME_DLL const table::Code* extra_code() const;
  size_t index_code_size() const { return index_code_size_; }
  const SyllableId* index_code_data() const { return index_code_; }
  Code index_code() const;
  Code code() const;
  double credibility() const { return credibility_; }
  double quality_len() const { return quality_len_; }
  // 同一 (索引路径, 音节) 的结果对各条边只有这两个加数不同：查一次索引，
  // 逐边改这两个数即可。
  void set_scores(double credibility, double quality_len) {
    credibility_ = credibility;
    quality_len_ = quality_len;
  }

 private:
  SyllableId index_code_[kMaxIndexCode] = {0, 0, 0};
  size_t index_code_size_ = 0;
  const table::Entry* entries_ = nullptr;
  const table::LongEntry* long_entries_ = nullptr;
  size_t size_ = 0;
  size_t cursor_ = 0;
  double credibility_ = 0.0;
  double quality_len_ = 0.0;
};

using TableQueryResult = map<int, vector<TableAccessor>>;

struct SyllableGraph;

// 索引节点查找的直映射小缓存：(索引段首地址, 音节 id) -> 节点。
// 组句时每个键都对同样的一批 (段, 音节) 反复二分，而索引段在映射文件里，
// 每一步探测都是一次 cache miss。表内容加载后不变，缓存命中即原结果。
struct TrunkNodeCache {
  struct Slot {
    const void* base = nullptr;
    SyllableId id = 0;
    bool hit = false;
    void* node = nullptr;
  };
  static const size_t kSlots = 4096;
  vector<Slot> slots;

  void clear() {
    if (slots.empty())
      slots.assign(kSlots, Slot());
    else
      fill(slots.begin(), slots.end(), Slot());
  }
  Slot& slot(const void* base, SyllableId id) {
    if (slots.empty()) clear();
    size_t h = (reinterpret_cast<uintptr_t>(base) >> 4) ^
               (static_cast<size_t>(id) * 2654435761u);
    return slots[h & (kSlots - 1)];
  }
};

// 沿音节路径在词典索引里下行的游标。状态全部就地存放（索引码最多 3 个
// 音节），复制不占堆：Table::Query 的广度优先搜索每步都要复制它。
class TableQuery {
 public:
  TableQuery(table::Index* index, TrunkNodeCache* cache)
      : lv1_index_(index), node_cache_(cache) {}

  TableAccessor Access(SyllableId syllable_id,
                       double credibility = 0.0,
                       double quality_len = 0.0) const;

  // down to next level
  bool Advance(SyllableId syllable_id,
               double credibility = 0.0,
               double quality_len = 0.0,
               size_t last_pos = 0);

  // up one level
  bool Backdate();

  // back to root
  void Reset();

  size_t level() const { return level_; }

  double credibility_sum() const {
    return level_ ? credibility_[level_ - 1] : 0.0;
  }
  double quality_len_sum() const {
    return level_ ? quality_len_[level_ - 1] : 0.0;
  }
  size_t last_pos() const { return level_ ? last_pos_[level_ - 1] : 0; }

 protected:
  static const size_t kMaxLevel = Code::kIndexCodeMaxLength;
  size_t level_ = 0;
  SyllableId index_code_[kMaxLevel] = {0, 0, 0};
  double credibility_[kMaxLevel] = {0.0, 0.0, 0.0};
  double quality_len_[kMaxLevel] = {0.0, 0.0, 0.0};
  size_t last_pos_[kMaxLevel] = {0, 0, 0};

 private:
  bool Walk(SyllableId syllable_id);

  TrunkNodeCache* node_cache_ = nullptr;
  table::HeadIndex* lv1_index_ = nullptr;
  table::TrunkIndex* lv2_index_ = nullptr;
  table::TrunkIndex* lv3_index_ = nullptr;
  table::TailIndex* lv4_index_ = nullptr;
};

// 表查询的边界：调用方只要"终点 >= min_end_pos"的结果时传入，搜索照常
// 走完（三级索引走满的词条带剩余码，可能一路匹配到很远处，不能按距离剪），
// 但不记录终点在 min_end_pos 之前的结果。
struct QueryBounds {
  size_t min_end_pos = 0;
};

class Table : public MappedFile {
 public:
  RIME_DLL Table(const path& file_path);
  RIME_DLL virtual ~Table();

  RIME_DLL bool Load();
  RIME_DLL bool Save();
  RIME_DLL bool Build(const Syllabary& syllabary,
                      Vocabulary& vocabulary,
                      size_t num_entries,
                      uint32_t dict_file_checksum = 0,
                      bool release_vocabulary = false,
                      const std::function<bool()>& on_vocabulary_indexed = {});
  RIME_DLL bool Build(const Syllabary& syllabary,
                      const CompactDictEntryList& entries,
                      size_t num_entries,
                      uint32_t dict_file_checksum = 0);

  bool GetSyllabary(Syllabary* syllabary);
  RIME_DLL string GetSyllableById(int syllable_id);
  RIME_DLL TableAccessor QueryWords(int syllable_id);
  RIME_DLL TableAccessor QueryPhrases(const Code& code);
  RIME_DLL bool Query(const SyllableGraph& syll_graph,
                      size_t start_pos,
                      TableQueryResult* result,
                      const QueryBounds* bounds = nullptr);
  RIME_DLL string GetEntryText(const table::Entry& entry);
  RIME_DLL std::string_view GetEntryTextView(const table::Entry& entry);

  uint32_t dict_file_checksum() const;
  table::Metadata* metadata() const { return metadata_; }
  bool IsStringTableAligned() const {
    return !metadata_ || StringTable::IsAligned(metadata_->string_table.get());
  }

 private:
  // Common file/metadata/syllabary setup shared by both Build() overloads.
  bool BeginBuild(const Syllabary& syllabary,
                  size_t num_entries,
                  uint32_t dict_file_checksum);
  bool FinishBuild();
  table::Index* BuildIndex(const Vocabulary& vocabulary, size_t num_syllables);
  table::Index* BuildIndex(const CompactDictEntryList& entries,
                           size_t num_syllables);
  table::HeadIndex* BuildHeadIndex(const Vocabulary& vocabulary,
                                   size_t num_syllables);
  table::TrunkIndex* BuildTrunkIndex(const Code& prefix,
                                     const Vocabulary& vocabulary);
  table::TailIndex* BuildTailIndex(const Code& prefix,
                                   const Vocabulary& vocabulary);
  bool BuildPhraseIndex(Code code,
                        const Vocabulary& vocabulary,
                        map<string, int>* index_data);
  Array<table::Entry>* BuildEntryArray(const ShortDictEntryList& entries);
  bool BuildEntryList(const ShortDictEntryList& src, List<table::Entry>* dest);
  bool BuildEntryList(const CompactDictEntryList& src,
                      size_t begin,
                      size_t end,
                      List<table::Entry>* dest);
  bool BuildEntry(const ShortDictEntry& dict_entry, table::Entry* entry);

  string GetString(const table::StringType& x);
  bool AddString(const string& src, table::StringType* dest, double weight);
  bool AddString(std::string_view src, table::StringType* dest, double weight);
  bool OnBuildStart();
  bool OnBuildFinish();
  bool OnLoad();

 protected:
  table::Metadata* metadata_ = nullptr;
  table::Syllabary* syllabary_ = nullptr;
  table::Index* index_ = nullptr;
  // 索引节点查找缓存（见 TrunkNodeCache）；表重新加载时清空。
  TrunkNodeCache node_cache_;
  the<StringTable> string_table_;
  the<StringTableBuilder> string_table_builder_;
};

}  // namespace rime

#endif  // RIME_TABLE_H_
