//
// Copyright RIME Developers
// Distributed under the BSD License
//
// Script translator
//
// 2011-07-10 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <stack>
#include <cmath>
#include <boost/algorithm/string/join.hpp>
#include <boost/range/adaptor/reversed.hpp>
#include <rime/common.h>
#include <rime/composition.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/language.h>
#include <rime/schema.h>
#include <rime/translation.h>
#include <rime/algo/syllabifier.h>
#include <rime/dict/corrector.h>
#include <rime/dict/dictionary.h>
#include <rime/dict/user_dictionary.h>
#include <rime/gear/poet.h>
#include <rime/gear/script_translator.h>
#include <rime/gear/translator_commons.h>

// static const char* quote_left = "\xef\xbc\x88";
// static const char* quote_right = "\xef\xbc\x89";

namespace rime {

namespace {

struct SyllabifyTask {
  const Code& code;
  const SyllableGraph& graph;
  size_t target_pos;
  function<void(SyllabifyTask* task,
                size_t depth,
                size_t current_pos,
                size_t next_pos)>
      push;
  function<void(SyllabifyTask* task, size_t depth)> pop;
};

static bool syllabify_dfs(SyllabifyTask* task,
                          size_t depth,
                          size_t current_pos) {
  if (depth == task->code.size()) {
    return current_pos == task->target_pos;
  }
  SyllableId syllable_id = task->code.at(depth);
  auto z = task->graph.edges.find(current_pos);
  if (z == task->graph.edges.end())
    return false;
  // favor longer spellings
  for (const auto& y : boost::adaptors::reverse(z->second)) {
    size_t end_vertex_pos = y.first;
    if (end_vertex_pos > task->target_pos)
      continue;
    auto x = y.second.find(syllable_id);
    if (x != y.second.end()) {
      task->push(task, depth, current_pos, end_vertex_pos);
      if (syllabify_dfs(task, depth + 1, end_vertex_pos))
        return true;
      task->pop(task, depth);
    }
  }
  return false;
}

inline static size_t rune_len_at(const string& text, size_t pos) {
  size_t len = 1;
  while (pos + len < text.size() &&
         (static_cast<unsigned char>(text[pos + len]) & 0xC0) == 0x80) {
    ++len;
  }
  return len;
}

inline static size_t rune_count(const string& text) {
  return static_cast<size_t>(std::count_if(
      text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
      }));
}

}  // anonymous namespace

class ScriptSyllabifier : public PhraseSyllabifier {
 public:
  ScriptSyllabifier(ScriptTranslator* translator,
                    Corrector* corrector,
                    const string& input,
                    size_t start,
                    bool second_pass = false)
      : translator_(translator),
        input_(input),
        start_(start),
        syllabifier_(translator->delimiters(),
                     translator->enable_completion(),
                     translator->strict_spelling(),
                     translator->canonicalizer()) {
    if (corrector) {
      syllabifier_.EnableCorrection(corrector);
    }
    syllabifier_.SetCorrectionScanWindow(translator->correction_scan_window());
    if (translator->enable_word_initial_deletion()) {
      syllabifier_.EnableWordInitialDeletion(
          translator->deletion_credibility());
    }
    if (translator->enable_transpose()) {
      syllabifier_.EnableTranspose(translator->transpose_credibility());
    }
    // 二遍拼接：del/sub/ins 三边只在二遍开，首遍保持纯净（主列表零污染）。
    // 例外：输入串不是合法全拼前缀且确有结构断裂时，首遍也放行
    // del/sub/ins——用户确实在打错字，"零污染"保护无意义。
    if (second_pass || !translator->typo_second_pass()) {
      if (translator->enable_deletion()) {
        syllabifier_.EnableDeletion(translator->deletion_credibility());
      }
      if (translator->enable_substitution()) {
        syllabifier_.EnableSubstitution(translator->substitution_credibility());
      }
      if (translator->enable_insertion()) {
        syllabifier_.EnableInsertion(translator->insertion_credibility());
      }
    } else {
      syllabifier_.EnableDegenerateTracking();  // 首遍记录二遍触发信号
      // 非法全拼前缀：首遍也开 del/sub/ins（同池竞争）。
      syllabifier_.EnableDegenerateFirstPass(
          translator->enable_deletion(), translator->deletion_credibility(),
          translator->enable_substitution(), translator->substitution_credibility(),
          translator->enable_insertion(), translator->insertion_credibility());
    }
  }
  void ClearGraph() {
    syllable_graph_.vertices.clear();
    syllable_graph_.edges.clear();
    syllable_graph_.indices.clear();
    syllable_graph_.input_length = 0;
    syllable_graph_.interpreted_length = 0;
  }
  bool HasDegenerateVertex() const {
    return syllabifier_.HasDegenerateVertex();
  }
  bool HasNormalVertex() const { return syllabifier_.HasNormalVertex(); }
  bool IsNormalPinyinPrefix(Prism& prism) {
    return syllabifier_.IsNormalPinyinPrefix(input_, prism);
  }
  const string& input() const { return input_; }
  // 整个输入能否只用普通全拼边读通（不含简拼、补全、纠错、模糊边）——
  // "每个音节都打完了"。按引擎自己建的音节图判断，与实际组句同口径：
  // 只看字符串会误判（jiaozuodo 的 do 在拼写表里读得通，组句却按补全猜）。
  bool IsAllNormalSyllables() const {
    set<size_t> reachable{0};
    for (const auto& from : syllable_graph_.edges) {
      if (reachable.find(from.first) == reachable.end()) continue;
      for (const auto& to : from.second) {
        if (to.first > syllable_graph_.input_length) break;
        for (const auto& spelling : to.second) {
          if (spelling.second.type == kNormalSpelling &&
              !spelling.second.is_correction) {
            reachable.insert(to.first);
            break;
          }
        }
      }
    }
    return reachable.find(syllable_graph_.input_length) != reachable.end();
  }

  virtual Spans Syllabify(const Phrase* phrase);
  size_t BuildSyllableGraph(Prism& prism);
  string GetPreeditString(const Phrase& cand) const;
  string GetOriginalSpelling(const Phrase& cand) const;
  bool IsCorrection(const Code& code, size_t code_length) const;

  const SyllableGraph& syllable_graph() const { return syllable_graph_; }

 protected:
  ScriptTranslator* translator_;
  string input_;
  size_t start_;
  Syllabifier syllabifier_;
  SyllableGraph syllable_graph_;
};

// 交错拼接（typo_second_pass_insert_after）：首遍候选先出 insert_after 个，
// 然后二遍纠错候选插进来出尽，再回到首遍续播。纠错候选不参与竞争
// （不抢首遍 top-1），但保证落在第一页可见区；纯 Union 追加会把
// 纠错词沉到首遍几十个候选之后，用户翻页都翻不到。
class InterleaveTranslation : public Translation {
 public:
  InterleaveTranslation(const an<Translation>& primary,
                        const an<Translation>& secondary,
                        size_t insert_after)
      : primary_(primary), secondary_(secondary), insert_after_(insert_after) {
    current_ = primary_;
    if (primary_ && primary_->exhausted()) {
      if (secondary_ && !secondary_->exhausted()) {
        primary_.reset();
        current_ = secondary_;
      } else {
        set_exhausted(true);
      }
    }
  }

  virtual bool Next();
  virtual an<Candidate> Peek();

 protected:
  an<Translation> primary_;
  an<Translation> secondary_;
  an<Translation> current_;
  size_t insert_after_;
  size_t primary_emitted_ = 0;
};

bool InterleaveTranslation::Next() {
  if (exhausted() || !current_)
    return false;
  if (current_ == primary_)
    ++primary_emitted_;
  current_->Next();
  for (;;) {
    if (!current_->exhausted()) {
      if (current_ == primary_ && secondary_ && !secondary_->exhausted() &&
          primary_emitted_ >= insert_after_) {
        current_ = secondary_;
        continue;
      }
      return true;
    }
    // current_ 耗尽：尝试切换
    if (current_ == primary_ && secondary_ && !secondary_->exhausted()) {
      current_ = secondary_;  // 首遍提前耗尽
      continue;
    }
    if (current_ == secondary_ && primary_) {
      current_ = primary_;  // 二遍放完，回首遍续播
      secondary_.reset();
      continue;
    }
    set_exhausted(true);
    return true;
  }
}

an<Candidate> InterleaveTranslation::Peek() {
  if (exhausted() || !current_)
    return nullptr;
  return current_->Peek();
}

class ScriptTranslation : public Translation {
 public:
  ScriptTranslation(ScriptTranslator* translator,
                    Corrector* corrector,
                    Poet* poet,
                    const string& input,
                    size_t start,
                    size_t end_of_input,
                    int max_sentences,
                    double sentence_cutoff_threshold,
                    bool second_pass = false)
      : translator_(translator),
        poet_(poet),
        start_(start),
        end_of_input_(end_of_input),
        syllabifier_(New<ScriptSyllabifier>(translator,
                                            corrector,
                                            input,
                                            start,
                                            second_pass)),
        max_sentences_(max_sentences),
        sentence_cutoff_threshold_(sentence_cutoff_threshold),
        enable_correction_(corrector) {
    set_exhausted(true);
  }
  bool Evaluate(Dictionary* dict, UserDictionary* user_dict);
  bool EvaluateWithGraph(Dictionary* dict, UserDictionary* user_dict);
  // 首遍音节图是否出现退化顶点（长输入的二遍触发信号）
  bool InputHasDegenerateVertex() const {
    return syllabifier_->HasDegenerateVertex();
  }
  // 输入是否含全拼顶点（纯简拼全顶点退化，不跑二遍）
  bool InputHasNormalVertex() const { return syllabifier_->HasNormalVertex(); }
  // 输入能否被全拼解释掉（质量门：能解释=用户还在正常打字/补全中）
  bool InputIsNormalPinyinPrefix(Prism& prism) {
    return syllabifier_->IsNormalPinyinPrefix(prism);
  }
  // 整串是否被某个词典词完整覆盖（含简拼）：是=输入有明确含义，不纠错
  bool InputHasCoveringWord() const { return had_covering_phrase_; }
  virtual bool Next();
  virtual an<Candidate> Peek();

 protected:
  bool CheckEmpty();
  bool IsNormalSpelling() const;
  bool PrepareCandidate();
  template <class QueryResult>
  void EnrollEntries(map<int, DictEntryList>& entries_by_end_pos,
                     const an<QueryResult>& query_result);
  WordGraph PrepareForMakingSentence(Dictionary* dict,
                                     UserDictionary* user_dict);
  // 组句用完后把词图记进跨帧记忆（见 .cpp 同名注释）。
  void RememberSentenceGraph(const WordGraph& graph, UserDictionary* user_dict);
  an<Sentence> MakeSentence(Dictionary* dict, UserDictionary* user_dict);
  deque<an<Sentence>> MakeSentences(Dictionary* dict,
                                    UserDictionary* user_dict);

  ScriptTranslator* translator_;
  Poet* poet_;
  size_t start_;
  size_t end_of_input_;
  an<ScriptSyllabifier> syllabifier_;

  an<DictEntryCollector> phrase_;
  an<UserDictEntryCollector> user_phrase_;
  deque<an<Sentence>> sentences_;

  an<Phrase> candidate_ = nullptr;
  size_t candidate_index_ = 0;
  enum CandidateSource {
    kUninitialized,
    kUserPhrase,
    kSysPhrase,
    kSentence,
  };
  CandidateSource candidate_source_ = kUninitialized;

  DictEntryCollector::reverse_iterator phrase_iter_;
  UserDictEntryCollector::reverse_iterator user_phrase_iter_;

  const size_t max_corrections_ = 4;
  size_t correction_count_ = 0;
  int max_sentences_ = 1;
  double sentence_cutoff_threshold_ = 0.1;

  bool enable_correction_;
  bool had_reliable_phrase_ = false;
  bool had_covering_phrase_ = false;
  bool had_reliable_user_phrase_ = false;
  // 本次组句是否经由 abbrev_sentences 门控（决定 quality 加成是否应用）
  bool abbrev_gate_fired_ = false;
};

// ScriptTranslator implementation

ScriptTranslator::ScriptTranslator(const Ticket& ticket)
    : Translator(ticket), Memory(ticket), TranslatorOptions(ticket) {
  if (!engine_)
    return;
  if (Config* config = engine_->schema()->config()) {
    config->GetInt(name_space_ + "/spelling_hints", &spelling_hints_);
    config->GetInt(name_space_ + "/max_word_length", &max_word_length_);
    config->GetInt(name_space_ + "/core_word_length", &core_word_length_);
    config->GetBool(name_space_ + "/always_show_comments",
                    &always_show_comments_);
    config->GetBool(name_space_ + "/enable_correction", &enable_correction_);
    config->GetBool(name_space_ + "/enable_transpose", &enable_transpose_);
    config->GetInt(name_space_ + "/correction_scan_window",
                   &correction_scan_window_);
    if (correction_scan_window_ < 1) correction_scan_window_ = 1;
    if (correction_scan_window_ > 8) correction_scan_window_ = 8;
    config->GetBool(name_space_ + "/enable_word_initial_deletion",
                    &enable_word_initial_deletion_);
    config->GetDouble(name_space_ + "/transpose_credibility",
                      &transpose_credibility_);
    config->GetBool(name_space_ + "/enable_deletion", &enable_deletion_);
    config->GetDouble(name_space_ + "/deletion_credibility",
                      &deletion_credibility_);
    config->GetBool(name_space_ + "/enable_substitution",
                    &enable_substitution_);
    config->GetDouble(name_space_ + "/substitution_credibility",
                      &substitution_credibility_);
    config->GetBool(name_space_ + "/enable_insertion", &enable_insertion_);
    config->GetDouble(name_space_ + "/insertion_credibility",
                      &insertion_credibility_);
    config->GetBool(name_space_ + "/typo_second_pass", &typo_second_pass_);
    config->GetInt(name_space_ + "/typo_second_pass_max_input_length",
                   &typo_second_pass_max_input_length_);
    config->GetInt(name_space_ + "/typo_second_pass_insert_after",
                   &typo_second_pass_insert_after_);
    config->GetBool(name_space_ + "/typo_second_pass_skip_normal_prefix",
                    &typo_second_pass_skip_normal_prefix_);
    config->GetDouble(name_space_ + "/typo_second_pass_compete_floor",
                      &typo_second_pass_compete_floor_);
    if (!config->GetBool(name_space_ + "/enable_word_completion",
                         &enable_word_completion_)) {
      enable_word_completion_ = enable_completion_;
    }
    config->GetInt(name_space_ + "/max_homophones", &max_homophones_);
    config->GetDouble(name_space_ + "/exact_match_bias", &exact_match_bias_);
    config->GetBool(name_space_ + "/abbrev_sentences", &abbrev_sentences_);
    config->GetDouble(name_space_ + "/sentence_quality_boost",
                      &sentence_quality_boost_);
    if (an<ConfigList> table =
            config->GetList(name_space_ + "/stable_prefix_bias")) {
      // 位置即档位：第 n 项 = 已显示 n 帧的档，超出表尾取末项；0 = 该档不设防。
      for (size_t i = 0; i < table->size() && i < 8; ++i) {
        const an<ConfigValue> item = table->GetValueAt(i);
        double value = 0.;
        if (item && item->GetDouble(&value) && value >= 0.) {
          stable_prefix_bias_.push_back(value);
        }
      }
      while (!stable_prefix_bias_.empty() && stable_prefix_bias_.back() == 0.) {
        stable_prefix_bias_.pop_back();
      }
    }
    poet_.reset(new Poet(language(), config));
    if (an<ConfigList> rules = config->GetList(name_space_ + "/canonicalize")) {
      the<Projection> canonicalizer(new Projection());
      if (canonicalizer->Load(rules)) {
        canonicalizer_ = std::move(canonicalizer);
      }
    }
  }
  if (enable_correction_) {
    if (auto* corrector = Corrector::Require("corrector")) {
      corrector_.reset(corrector->Create(ticket));
    }
  }
}

an<Translation> ScriptTranslator::Query(const string& input,
                                        const Segment& segment) {
  if (!dict_ || !dict_->loaded())
    return nullptr;
  if (!segment.HasAnyTagIn(tags_))
    return nullptr;
  DLOG(INFO) << "input = '" << input << "', [" << segment.start << ", "
             << segment.end << ")";

  FinishSession();

  bool enable_user_dict =
      user_dict_ && user_dict_->loaded() && !IsUserDictDisabledFor(input);

  size_t end_of_input = engine_->context()->input().length();
  // the translator should survive translations it creates
  auto primary = New<ScriptTranslation>(
      this, corrector_.get(), poet_.get(), input, segment.start, end_of_input,
      max_sentences_, sentence_cutoff_threshold_);
  if (!primary ||
      !primary->Evaluate(dict_.get(),
                         enable_user_dict ? user_dict_.get() : NULL)) {
    poet_->clear_stable_prefix();
    return nullptr;
  }
  an<Translation> result = primary;
  // 二遍拼接（typo_second_pass）：触发时带 del/sub/ins 边重查一遍，结果
  // 经交错拼接插入首遍候选之后（insert_after 个首遍候选后插入；0=纯追加
  // 二遍拼接：首遍候选先出 insert_after 个，纠错候选插进来，再回首遍续播。
  // 不抢 top-1（主列表零污染），max_sentences=0 关闭二遍组句。触发门槛：
  // 输入含全拼顶点（纯简拼不跑）+ 短输入或结构断裂 + 两道质量门未拦
  // （能按全拼解释 / 能被词典词整串吃掉 = 候选已贴近目标，不纠错）。
  if (typo_second_pass_ && typo_second_pass_insert_after_ > 0 &&
      (enable_deletion_ || enable_substitution_ || enable_insertion_) &&
      primary->InputHasNormalVertex() &&
      (input.length() <= (size_t)typo_second_pass_max_input_length_ ||
       primary->InputHasDegenerateVertex())) {
    bool skip = typo_second_pass_skip_normal_prefix_ &&
                (primary->InputIsNormalPinyinPrefix(*dict_->prism()) ||
                 primary->InputHasCoveringWord());
    if (!skip) {
      auto second = New<ScriptTranslation>(
          this, corrector_.get(), poet_.get(), input, segment.start,
          end_of_input, /*max_sentences=*/0, sentence_cutoff_threshold_,
          /*second_pass=*/true);
      if (second->Evaluate(dict_.get(),
                           enable_user_dict ? user_dict_.get() : NULL)) {
        an<Translation> tail = New<InterleaveTranslation>(
            primary, second, (size_t)typo_second_pass_insert_after_);
        // 竞争晋升（见 script_translator.h 注释）：只比两个头部的 quality，
        // 赢过裕度才动 #1；重切分跨度不参与比较（v1 的失败机理）。
        if (typo_second_pass_compete_floor_ >= 0) {
          auto best = second->Peek();
          auto front = primary->Peek();

          if (best && front &&
              best->quality() - front->quality() >
                  typo_second_pass_compete_floor_) {
            auto promoted = New<UnionTranslation>();
            *promoted += New<UniqueTranslation>(best);
            *promoted += tail;
            result = promoted;
          } else {
            result = tail;
          }
        } else {
          result = tail;
        }
      }
    }
  }
  // 惯性只在本次组句时生效；整音节帧的首位候选记为下一帧的显示文字。
  poet_->clear_stable_prefix();
  RememberStableFrame(result->Peek());
  auto deduped = New<DistinctTranslation>(result);
  if (contextual_suggestions_) {
    return poet_->ContextualWeighted(deduped, input, segment.start, this);
  }
  return deduped;
}

// 前缀惯性（2026-11-25）：续打是用户对已显示文字的隐式确认。新输入以同段
// 最近一帧的输入为前缀、且整个输入由完整全拼音节组成（每个音节都打完了）
// 时，上一个整音节帧的首位候选就是用户看到的前缀，交给 Poet 给与之一致
// 的路径按字加分。只认整音节帧：音节打了一半的帧显示的多是补全或纠错边
// 的猜测（jiaozuod→焦作东），拿它当"已确认"会让惯性去保猜测。简拼、混拼、
// 带错字的输入因此不参与；退格、改段、重新组字也都不是续打。
// 同一输入被重译（选项变更等）沿用这一帧自己的显示文字，结果不因重译而变。
void ScriptTranslator::ApplyStablePrefix(ScriptSyllabifier& syllabifier,
                                         size_t start) {
  const string& input = syllabifier.input();
  if (start == stable_start_ && input == stable_input_) {
    poet_->set_stable_prefix(stable_display_, stable_display_ages_,
                             stable_prefix_bias_);
    return;
  }
  stable_frame_ = false;
  stable_display_.clear();
  stable_display_ages_.clear();
  // 整音节帧：组句后把首位候选记为"用户看到的显示"，无论这一帧是否续打。
  if (!stable_prefix_bias_.empty() && syllabifier.IsAllNormalSyllables()) {
    stable_frame_ = true;
    // 续打：同段、新输入以最近一帧的输入为前缀。
    if (start == stable_start_ && !stable_input_.empty() &&
        !stable_top_.empty() && input.length() > stable_input_.length() &&
        input.compare(0, stable_input_.length(), stable_input_) == 0) {
      stable_display_ = stable_top_;
      stable_display_ages_ = stable_ages_;
    }
  }
  stable_input_ = input;
  stable_start_ = start;
  poet_->set_stable_prefix(stable_display_, stable_display_ages_,
                           stable_prefix_bias_);
}

void ScriptTranslator::RememberStableFrame(const an<Candidate>& top) {
  if (!stable_frame_) return;
  stable_frame_ = false;
  const string text = top ? top->text() : string();
  vector<size_t> ages;
  // 与上一帧首位候选逐字比对：没变的字已显示帧数 +1，其余是新字。
  size_t a = 0, b = 0;
  while (a < text.size() && b < stable_top_.size()) {
    const size_t la = rune_len_at(text, a);
    const size_t lb = rune_len_at(stable_top_, b);
    if (la != lb || stable_top_.compare(b, lb, text, a, la) != 0) break;
    ages.push_back(ages.size() < stable_ages_.size()
                       ? stable_ages_[ages.size()] + 1
                       : 1);
    a += la;
    b += lb;
  }
  ages.resize(rune_count(text), 1);
  stable_top_ = text;
  stable_ages_ = ages;
}

int ScriptTranslator::core_word_length() const {
  if (max_word_length_ <= 0) {
    return core_word_length_;
  }
  return (std::min)(core_word_length_, max_word_length_);
}

static bool exceed_upperlimit(int length, int upper_limit) {
  return upper_limit > 0 && length > upper_limit;
}

bool ScriptTranslator::SaveCommitEntry(CommitEntry& commit_entry) {
  if (exceed_upperlimit(commit_entry.Length(), max_word_length())) {
    UpdateElements(commit_entry);
  } else {
    commit_entry.Save();
  }
  return true;
}

bool ScriptTranslator::ConcatenatePhrases(CommitEntry& commit_entry,
                                          const vector<an<Phrase>>& phrases) {
  const int kCoreWordLength = core_word_length();
  const int n = phrases.size();
  for (int i = 0; i < n; ++i) {
    int cur_len = 0;
    int j = i;
    for (; j < n; ++j) {
      commit_entry.AppendPhrase(phrases.at(j));
      cur_len += phrases.at(j)->code().size();
      if (kCoreWordLength <= 0 || cur_len > kCoreWordLength) {
        break;
      }
      SaveCommitEntry(commit_entry);
    }
    if (kCoreWordLength > 0) {
      if (j == i) {
        SaveCommitEntry(commit_entry);
      }
      commit_entry.Clear();
    }
  }
  SaveCommitEntry(commit_entry);
  commit_entry.Clear();

  return true;
}

bool ScriptTranslator::ProcessSegmentOnCommit(CommitEntry& commit_entry,
                                              const Segment& seg) {
  auto phrase =
      As<Phrase>(Candidate::GetGenuineCandidate(seg.GetSelectedCandidate()));
  bool recognized = Language::intelligible(phrase, this);
  if (recognized) {
    queue_.push_back(phrase);
  }

  if (!recognized || seg.status >= Segment::kConfirmed) {
    ConcatenatePhrases(commit_entry, queue_);
    queue_.clear();
  }

  return true;
}

string ScriptTranslator::FormatPreedit(const string& preedit) {
  string result = preedit;
  preedit_formatter_.Apply(&result);
  return result;
}

string ScriptTranslator::Spell(const Code& code) {
  string result;
  vector<string> syllables;
  if (!dict_ || !dict_->Decode(code, &syllables) || syllables.empty())
    return result;
  result = boost::algorithm::join(syllables, string(1, delimiters_.at(0)));
  comment_formatter_.Apply(&result);
  return result;
}

string ScriptTranslator::GetPrecedingText(size_t start) const {
  return !contextual_suggestions_ ? string()
         : start > 0 ? engine_->context()->composition().GetTextBefore(start)
                     : engine_->context()->commit_history().latest_text();
}

bool ScriptTranslator::UpdateElements(const CommitEntry& commit_entry) {
  bool update_elements = false;
  // avoid updating single character entries within a phrase which is
  // composed with single characters only
  if (commit_entry.elements.size() > 1) {
    for (const DictEntry* e : commit_entry.elements) {
      if (e->code.size() > 1) {
        update_elements = true;
        break;
      }
    }
  }
  if (update_elements) {
    for (const DictEntry* e : commit_entry.elements) {
      user_dict_->UpdateEntry(*e, 0);
    }
  }
  return true;
}

bool ScriptTranslator::Memorize(const CommitEntry& commit_entry) {
  UpdateElements(commit_entry);
  user_dict_->UpdateEntry(commit_entry, 1);
  return true;
}

// ScriptSyllabifier implementation

Spans ScriptSyllabifier::Syllabify(const Phrase* phrase) {
  Spans result;
  vector<size_t> vertices;
  vertices.push_back(start_);
  SyllabifyTask task{phrase->code(), syllable_graph_, phrase->end() - start_,
                     [&](SyllabifyTask*, size_t, size_t, size_t next_pos) {
                       vertices.push_back(start_ + next_pos);
                     },
                     [&](SyllabifyTask*, size_t) { vertices.pop_back(); }};
  if (syllabify_dfs(&task, 0, phrase->start() - start_)) {
    result.set_vertices(std::move(vertices));
  }
  return result;
}

size_t ScriptSyllabifier::BuildSyllableGraph(Prism& prism) {
  return (size_t)syllabifier_.BuildSyllableGraph(input_, prism,
                                                 &syllable_graph_);
}

bool ScriptSyllabifier::IsCorrection(const Code& code,
                                     size_t code_length) const {
  vector<bool> path_attributes;
  path_attributes.reserve(8);

  SyllabifyTask task{
      code, syllable_graph_, code_length,
      // push
      [&](SyllabifyTask* task, size_t depth, size_t current_pos,
          size_t next_pos) {
        auto id = task->code[depth];

        auto start_iter = syllable_graph_.edges.find(current_pos);
        if (start_iter != syllable_graph_.edges.end()) {
          auto end_iter = start_iter->second.find(next_pos);
          if (end_iter != start_iter->second.end()) {
            auto prop_iter = end_iter->second.find(id);
            if (prop_iter != end_iter->second.end()) {
              path_attributes.push_back(prop_iter->second.is_correction);
              return;
            }
          }
        }
        // edge not found
        path_attributes.push_back(false);
      },
      // pop
      [&](SyllabifyTask*, size_t) { path_attributes.pop_back(); }};

  if (syllabify_dfs(&task, 0, 0)) {
    for (bool is_correction : path_attributes) {
      if (is_correction)
        return true;
    }
  }
  return false;
}

string ScriptSyllabifier::GetPreeditString(const Phrase& cand) const {
  const auto& delimiters = translator_->delimiters();
  std::stack<size_t> lengths;
  string output;
  SyllabifyTask task{
      cand.matching_code(), syllable_graph_, cand.end() - start_,
      [&](SyllabifyTask*, size_t depth, size_t current_pos, size_t next_pos) {
        size_t len = output.length();
        if (depth > 0 && len > 0 &&
            delimiters.find(output[len - 1]) == string::npos) {
          output += delimiters.at(0);
        }
        output += input_.substr(current_pos, next_pos - current_pos);
        lengths.push(len);
      },
      [&](SyllabifyTask*, size_t) {
        output.resize(lengths.top());
        lengths.pop();
      }};
  if (syllabify_dfs(&task, 0, cand.start() - start_)) {
    return translator_->FormatPreedit(output);
  } else {
    return string();
  }
}

string ScriptSyllabifier::GetOriginalSpelling(const Phrase& cand) const {
  if (translator_ &&
      static_cast<int>(cand.code().size()) <= translator_->spelling_hints()) {
    return translator_->Spell(cand.code());
  }
  return string();
}

template <class Ptr, class Iter>
static bool has_exact_match_phrase(Ptr ptr, Iter iter, size_t consumed) {
  return ptr && iter->first == consumed && !iter->second.exhausted() &&
         iter->second.Peek()->IsExactMatch();
}

// ScriptTranslation implementation

bool ScriptTranslation::Evaluate(Dictionary* dict, UserDictionary* user_dict) {
  return EvaluateWithGraph(dict, user_dict);
}

bool ScriptTranslation::EvaluateWithGraph(Dictionary* dict,
                                          UserDictionary* user_dict) {
  size_t consumed = syllabifier_->BuildSyllableGraph(*dict->prism());
  // 音节图建好才知道这一帧是否由完整音节组成，所以惯性在这里才定。
  translator_->ApplyStablePrefix(*syllabifier_, start_);
  const auto& syllable_graph = syllabifier_->syllable_graph();
  bool predict_word = translator_->enable_word_completion() &&
                      start_ + consumed == end_of_input_;

  phrase_ =
      dict->Lookup(syllable_graph, 0, &translator_->blacklist(), predict_word);
  if (user_dict) {
    const size_t kUnlimitedDepth = 0;
    const size_t kNumSyllablesToPredictWord = 4;
    user_phrase_ =
        user_dict->Lookup(syllable_graph, 0, kUnlimitedDepth,
                          predict_word ? kNumSyllablesToPredictWord : 0);
  }
  if (!phrase_ && !user_phrase_)
    return false;

  // 精确读音加成：只在本帧每个音节都打完、且有补全候选同台时生效。
  if (phrase_ && translator_->exact_match_bias() != 0. && predict_word &&
      syllabifier_->IsAllNormalSyllables()) {
    auto exact = phrase_->find(consumed);
    if (exact != phrase_->end()) {
      exact->second.SetExactMatchBias(translator_->exact_match_bias());
    }
  }
  if (phrase_)
    phrase_iter_ = phrase_->rbegin();
  if (user_phrase_)
    user_phrase_iter_ = user_phrase_->rbegin();

  auto is_correction_match = [&](auto& iter_pair, size_t len) {
    if (iter_pair.first != len || iter_pair.second.exhausted())
      return false;
    return syllabifier_->IsCorrection(iter_pair.second.Peek()->code, len);
  };

  bool has_reliable_phrase =
      has_exact_match_phrase(phrase_, phrase_iter_, consumed) &&
      !is_correction_match(*phrase_iter_, consumed);
  // 整串被词典词吃掉（允许简拼/补全拼写）：用户输入本身有明确含义，
  // 属"候选已贴近目标"，二遍纠错不该介入（如 wlde 应给 未来的/我懒得）。
  had_covering_phrase_ = phrase_ && phrase_iter_->first == consumed &&
                         !phrase_iter_->second.exhausted() &&
                         !is_correction_match(*phrase_iter_, consumed);

  bool has_reliable_user_phrase =
      has_exact_match_phrase(user_phrase_, user_phrase_iter_, consumed) &&
      !is_correction_match(*user_phrase_iter_, consumed);
  had_reliable_phrase_ = has_reliable_phrase;
  had_reliable_user_phrase_ = has_reliable_user_phrase;

  bool has_at_least_two_syllables = syllable_graph.edges.size() >= 2;
  // 简拼/混合输入：整段精确匹配词（如 shin→十年，靠 abbrev 边命中）不再
  // 压制组句搜索——让带语法模型的句子候选与词候选同台竞争。纯全拼输入
  // 无 abbrev 边，行为不变。
  bool has_abbrev_input = false;
  bool has_full_input = false;
  for (const auto& idx : syllable_graph.indices) {
    for (const auto& sp : idx.second) {
      for (const auto* props : sp.second) {
        if (props->type == kAbbreviation) {
          has_abbrev_input = true;
        } else if (props->type == kNormalSpelling) {
          has_full_input = true;
        }
        if (has_abbrev_input && has_full_input)
          break;
      }
      if (has_abbrev_input && has_full_input)
        break;
    }
    if (has_abbrev_input && has_full_input)
      break;
  }
  DLOG(INFO) << "sentence gate:"
             << " consumed=" << consumed
             << " reliable_phrase=" << has_reliable_phrase
             << " reliable_user=" << has_reliable_user_phrase
             << " two_syl=" << has_at_least_two_syllables
             << " abbrev_input=" << has_abbrev_input;
  // make sentences when there is no exact-matching phrase candidate
  abbrev_gate_fired_ = has_abbrev_input && has_full_input &&
                       translator_->abbrev_sentences() && has_reliable_phrase;
  if (has_at_least_two_syllables &&
      (!has_reliable_phrase || abbrev_gate_fired_) &&
      !has_reliable_user_phrase) {
    if (max_sentences_ > 1)
      sentences_ = MakeSentences(dict, user_dict);
    else if (max_sentences_) {
      auto sentence = MakeSentence(dict, user_dict);
      if (sentence)
        sentences_ = {sentence};
      else
        sentences_.clear();
    }
  }

  return !CheckEmpty();
}

bool ScriptTranslation::Next() {
  do {
    if (exhausted())
      return false;
    if (candidate_source_ == kUninitialized) {
      PrepareCandidate();  // to determine candidate_source_
    }
    switch (candidate_source_) {
      case kUninitialized:
        break;
      case kSentence:
        if (!sentences_.empty())
          sentences_.pop_front();
        break;
      case kUserPhrase: {
        UserDictEntryIterator& uter(user_phrase_iter_->second);
        if (!uter.Next()) {
          ++user_phrase_iter_;
        }
      } break;
      case kSysPhrase: {
        DictEntryIterator& iter(phrase_iter_->second);
        if (!iter.Next()) {
          ++phrase_iter_;
        }
      } break;
    }
    candidate_.reset();
    candidate_source_ = kUninitialized;
    if (enable_correction_) {
      // populate next candidate and skip it if it's a correction beyond max
      // numbers.
      if (!PrepareCandidate()) {
        break;
      }
    }
  } while (enable_correction_ &&
           syllabifier_->IsCorrection(candidate_->code(),
                                      candidate_->end() - start_) &&
           // limit the number of correction candidates
           ++correction_count_ > max_corrections_);
  if (!CheckEmpty()) {
    ++candidate_index_;
    return true;
  }
  return false;
}

an<Candidate> ScriptTranslation::Peek() {
  if (candidate_source_ == kUninitialized && !PrepareCandidate()) {
    return nullptr;
  }
  if (candidate_->preedit().empty()) {
    candidate_->set_preedit(syllabifier_->GetPreeditString(*candidate_));
  }
  if (candidate_->comment().empty()) {
    auto spelling = syllabifier_->GetOriginalSpelling(*candidate_);
    if (!spelling.empty() && (translator_->always_show_comments() ||
                              spelling != candidate_->preedit())) {
      candidate_->set_comment(/*quote_left + */ spelling /* + quote_right*/);
    }
  }
  candidate_->set_syllabifier(syllabifier_);
  return candidate_;
}

static bool always_true() {
  return true;
}

template <typename T>
inline static bool prefer_user_phrase(
    T user_phrase_weight,
    T sys_phrase_weight,
    function<bool()> compare_on_tie = always_true) {
  return user_phrase_weight > sys_phrase_weight ||
         (user_phrase_weight == sys_phrase_weight && compare_on_tie());
}

bool ScriptTranslation::PrepareCandidate() {
iter_incremented:
  if (exhausted()) {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
  if (!sentences_.empty()) {
    candidate_source_ = kSentence;
    candidate_ = sentences_[0];
    // 句子候选 quality：上游从不设置（默认 0），句子在跨翻译器合并时
    // 系统性吃亏。显式配置 sentence_quality_boost（≠0）时按词候选同款
    // 公式补设（B 为对数平移，保持句子间按权重排序）；默认 0 = 不设，
    // 完全保持上游行为。实验记录：B=0（仅 exp(weight)）使混合 +1.0，
    // 但会把低权垃圾句（hello→和来咯）抬到英文之上，未定档。
    double boost =
        abbrev_gate_fired_ ? translator_->sentence_quality_boost() : 0.;
    if (boost != 0.) {
      sentences_[0]->set_quality(std::exp(sentences_[0]->weight() + boost) +
                                 translator_->initial_quality());
    }
    return true;
  }
  const size_t full_code_length = end_of_input_ - start_;
  size_t user_phrase_code_length = 0;
  if (user_phrase_ && user_phrase_iter_ != user_phrase_->rend()) {
    user_phrase_code_length = user_phrase_iter_->first;
  }
  size_t phrase_code_length = 0;
  if (phrase_ && phrase_iter_ != phrase_->rend()) {
    phrase_code_length = phrase_iter_->first;
  }
  if (user_phrase_code_length > 0 &&
      prefer_user_phrase(
          user_phrase_code_length, phrase_code_length,
          // 編碼長度相同時, 用戶詞優先
          [this, full_code_length, phrase_code_length]() {
            UserDictEntryIterator& uter = user_phrase_iter_->second;
            DictEntryIterator& iter = phrase_iter_->second;
            // 但若用戶詞爲糾錯結果, 則免去優先權, 回歸權重比較
            bool user_is_correction = syllabifier_->IsCorrection(
                uter.Peek()->code, phrase_code_length);
            if (user_is_correction) {
              // 因對糾錯候選施加了較大懲罰, 通常結果爲 系統原文 > 用戶糾錯
              // 兩者皆糾錯時, 用戶詞的動態權重有助達成 用戶糾錯 > 系統糾錯
              return uter.Peek()->weight >= iter.Peek()->weight;
            }
            // 長詞聯想之前須至少出一個嚴格匹配的候選
            // 故確定首選之際, 系統嚴格匹配 > 用戶長詞聯想
            const int kNumExactMatchOnTop = 1;
            return candidate_index_ >= kNumExactMatchOnTop ||
                   prefer_user_phrase(
                       has_exact_match_phrase(user_phrase_, user_phrase_iter_,
                                              full_code_length),
                       has_exact_match_phrase(phrase_, phrase_iter_,
                                              full_code_length));
          })) {
    UserDictEntryIterator& uter = user_phrase_iter_->second;
    const auto& entry = uter.Peek();
    DLOG(INFO) << "user phrase '" << entry->text
               << "', code length: " << user_phrase_code_length;
    candidate_source_ = kUserPhrase;
    candidate_ =
        New<Phrase>(translator_->language(),
                    entry->IsPredictiveMatch() ? "completion" : "user_phrase",
                    start_, start_ + user_phrase_code_length, entry);
    candidate_->set_quality(std::exp(entry->weight) +
                            translator_->initial_quality() +
                            (entry->quality_len / full_code_length));
    return true;
  } else if (phrase_code_length > 0) {
    DictEntryIterator& iter = phrase_iter_->second;
    if (iter.exhausted()) {
      ++phrase_iter_;
      goto iter_incremented;
    }
    const auto& entry = iter.Peek();
    DLOG(INFO) << "phrase '" << entry->text
               << "', code length: " << phrase_code_length;
    candidate_source_ = kSysPhrase;
    candidate_ =
        New<Phrase>(translator_->language(),
                    entry->IsPredictiveMatch() ? "completion" : "phrase",
                    start_, start_ + phrase_code_length, entry);
    candidate_->set_quality(std::exp(entry->weight) +
                            translator_->initial_quality() +
                            (entry->quality_len / full_code_length));
    return true;
  } else {
    candidate_source_ = kUninitialized;
    candidate_ = nullptr;
    return false;
  }
}

bool ScriptTranslation::CheckEmpty() {
  set_exhausted((!phrase_ || phrase_iter_ == phrase_->rend()) &&
                (!user_phrase_ || user_phrase_iter_ == user_phrase_->rend()));
  return exhausted();
}

template <class QueryResult>
void ScriptTranslation::EnrollEntries(
    map<int, DictEntryList>& entries_by_end_pos,
    const an<QueryResult>& query_result) {
  if (query_result) {
    for (auto& y : *query_result) {
      DictEntryList& homophones = entries_by_end_pos[y.first];
      while (homophones.size() < (size_t)translator_->max_homophones() &&
             !y.second.exhausted()) {
        homophones.push_back(y.second.Peek());
        if (!y.second.Next())
          break;
      }
    }
  }
}

// ===== 组句词图的跨帧记忆 =====
//
// 组句前要把音节图上每一对 (起点, 终点) 的词条查出来（静态词典一遍、用户
// 词典一遍），这是逐键开销的大头，长句时随长度平方增长。连续往下敲时，新
// 输入是旧输入后面多几个字母：如果新音节图里"终点落在某一旧帧末尾之前"的
// 边与那一帧逐条相同，这些终点的词条就与那一帧逐位相同，直接拿来用，只查
// 终点在旧末尾之后的。
//
// 为什么留几帧而不是只留上一帧：音节图有全局剪枝（末尾是不是完整音节决定
// 整图的缩写边留不留），相邻两帧的旧部分常常对不上，隔一两帧才又一样。
//
// 复用前逐项核对（任何一条不满足就不用这一帧，结果与不开记忆时相同）：
//   1. 段起点相同，且新输入以旧输入为前缀（中间插字、回删、换段都不满足）；
//   2. 挂没挂用户词典没变；挂了的话 tick 没变（用户词条的权重含时间衰减）；
//   3. 新音节图里"终点 < 旧末尾"的全部边与旧帧逐条相同（起点、终点、音节、
//      类型、纠错标记、可信度）。静态词典与用户词典的查询只读这些，所以
//      输入相同、输出必然相同。
// RIME_VERIFY_SENTENCE_MEMO=1 时每帧同时全量重查一遍逐项比对，不一致写 ERROR。

namespace {

using SentenceMemo = ScriptTranslator::SentenceGraphMemo;

bool sentence_memo_verify() {
  static const bool enabled = [] {
    const char* v = std::getenv("RIME_VERIFY_SENTENCE_MEMO");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return enabled;
}

// 音节图里"起点 < from_limit"的全部边（终点不限），保持 indices 本来的次序
// （起点、音节有序，同一 (起点, 音节) 下保持向量原序）。
void collect_edge_marks(const SyllableGraph& graph,
                        size_t from_limit,
                        vector<SentenceMemo::EdgeMark>& marks) {
  marks.clear();
  for (const auto& from : graph.indices) {
    if (from.first >= from_limit)
      break;
    for (const auto& spelling : from.second) {
      for (const auto* p : spelling.second) {
        marks.push_back({from.first, p->end_pos, spelling.first, (int)p->type,
                         p->is_correction, p->credibility});
      }
    }
  }
}

// 两个按起点排好的边表从哪个位置开始对不上（取最小的那个位置）；全同返回
// fallback。终点 <= e 的词条只读"起点 <= e"的边，所以这个位置之前的终点
// 都可以复用。
size_t reusable_upto(const vector<SentenceMemo::EdgeMark>& a,
                     const vector<SentenceMemo::EdgeMark>& b,
                     size_t fallback) {
  size_t i = 0, j = 0, limit = fallback;
  while (i < a.size() || j < b.size()) {
    const size_t p = i < a.size() ? a[i].from : b[j].from;
    const size_t q = j < b.size() ? b[j].from : a[i].from;
    const size_t at = (std::min)(p, q);
    size_t i2 = i, j2 = j;
    while (i2 < a.size() && a[i2].from == at) ++i2;
    while (j2 < b.size() && b[j2].from == at) ++j2;
    if (i2 - i != j2 - j ||
        !std::equal(a.begin() + i, a.begin() + i2, b.begin() + j)) {
      limit = (std::min)(limit, at);
    }
    i = i2;
    j = j2;
  }
  return limit;
}

bool same_entry(const an<DictEntry>& a, const an<DictEntry>& b) {
  if (!a || !b) return a == b;
  return a->text == b->text && a->comment == b->comment &&
         a->code == b->code && a->weight == b->weight &&
         a->commit_count == b->commit_count &&
         a->quality_len == b->quality_len &&
         a->matching_code_size == b->matching_code_size;
}

// 调试核对：两个词图逐项比较（键集合 + 每格词条），返回是否一致。
bool word_graph_equals(const WordGraph& one,
                       const WordGraph& other,
                       string* first_diff) {
  auto i = one.begin();
  auto j = other.begin();
  while (i != one.end() && j != other.end()) {
    if (i->first != j->first) {
      *first_diff = "start " + std::to_string(i->first) + " vs " +
                    std::to_string(j->first);
      return false;
    }
    auto p = i->second.begin();
    auto q = j->second.begin();
    while (p != i->second.end() && q != j->second.end()) {
      if (p->first != q->first || p->second.size() != q->second.size()) {
        *first_diff = "end " + std::to_string(p->first) + "/" +
                      std::to_string(p->second.size()) + " vs " +
                      std::to_string(q->first) + "/" +
                      std::to_string(q->second.size()) + " at start " +
                      std::to_string(i->first);
        return false;
      }
      for (size_t k = 0; k < p->second.size(); ++k) {
        if (!same_entry(p->second[k], q->second[k])) {
          *first_diff = "entry " + std::to_string(k) + " at [" +
                        std::to_string(i->first) + "," +
                        std::to_string(p->first) + "]";
          return false;
        }
      }
      ++p;
      ++q;
    }
    if (p != i->second.end() || q != j->second.end()) {
      *first_diff = "end list length differs at start " +
                    std::to_string(i->first);
      return false;
    }
    ++i;
    ++j;
  }
  if (i != one.end() || j != other.end()) {
    *first_diff = "start list length differs";
    return false;
  }
  return true;
}

}  // namespace

WordGraph ScriptTranslation::PrepareForMakingSentence(
    Dictionary* dict,
    UserDictionary* user_dict) {
  const int kMaxSyllablesForUserPhraseQuery = 5;
  const auto& syllable_graph = syllabifier_->syllable_graph();
  const string& input = syllabifier_->input();
  const size_t length = syllable_graph.interpreted_length;

  auto enroll = [&](WordGraph& graph, size_t skip_end_below) {
    QueryBounds bounds;
    bounds.min_end_pos = skip_end_below;
    for (const auto& x : syllable_graph.edges) {
      auto& same_start_pos = graph[(int)x.first];
      if (user_dict) {
        EnrollEntries(same_start_pos,
                      user_dict->Lookup(syllable_graph, x.first,
                                        kMaxSyllablesForUserPhraseQuery, 0,
                                        0.0, skip_end_below));
      }
      // merge lookup results
      EnrollEntries(same_start_pos,
                    dict->Lookup(syllable_graph, x.first,
                                 &translator_->blacklist(), false, 0.0,
                                 skip_end_below, skip_end_below ? &bounds : nullptr));
    }
  };

  // 能接着用的那一帧（见本节开头的三条）。
  SentenceMemo* reuse = nullptr;
  size_t reuse_upto = 0;
  const uint64_t tick_before = user_dict ? user_dict->tick() : 0;
  vector<SentenceMemo::EdgeMark> marks;
  for (auto& memo : translator_->sentence_memos_) {
    if (!memo.valid || memo.start != start_ ||
        memo.has_user_dict != !!user_dict ||
        (user_dict && memo.user_tick != tick_before) ||
        input.size() <= memo.input.size() || length < memo.length) {
      continue;
    }
    if (input.compare(0, memo.input.size(), memo.input) != 0)
      continue;
    collect_edge_marks(syllable_graph, memo.length, marks);
    reuse_upto = reusable_upto(memo.edges, marks, memo.length);
    if (reuse_upto > 0) {
      reuse = &memo;
      break;
    }
  }

  WordGraph graph;
  const bool reused = reuse != nullptr;
  if (reused) {
    for (const auto& x : syllable_graph.edges) {
      auto found = reuse->graph.find((int)x.first);
      if (found == reuse->graph.end())
        continue;
      auto& target = graph[(int)x.first];
      for (const auto& y : found->second) {
        if (y.first >= 0 && (size_t)y.first < reuse_upto && !y.second.empty())
          target[y.first] = y.second;
      }
    }
  }
  enroll(graph, reused ? reuse_upto : 0);

  // 查新终点的途中用户词典 tick 变了（别的进程刚提交过）：新旧词条的时间
  // 衰减口径不一，整帧重来。
  if (reused && user_dict && user_dict->tick() != tick_before) {
    graph.clear();
    enroll(graph, 0);
  }
  if (sentence_memo_verify()) {
    WordGraph full;
    enroll(full, 0);
    string diff;
    if (!word_graph_equals(graph, full, &diff)) {
      LOG(ERROR) << "sentence graph memo mismatch: " << diff << " input='"
                 << input << "' (memo input '" << (reuse ? reuse->input : string())
                 << "', reused=" << reused
                 << ", user=" << !!user_dict << ")";
      // 诊断：列出两边不一致的格子（终点、词条数、各自前几个词/权重×1000）。
      auto describe = [&](const WordGraph& g, int s, int e) -> string {
        auto x = g.find(s);
        if (x == g.end()) return "(start absent)";
        auto y = x->second.find(e);
        if (y == x->second.end()) return "(absent)";
        string t = std::to_string(y->second.size()) + ":";
        for (const auto& item : y->second) {
          t += (item ? item->text : string("?")) + "/" +
               std::to_string((long)(item->weight * 1000));
          if (item) {
            vector<string> syl;
            if (dict->Decode(item->code, &syl))
              for (const auto& u : syl) t += "." + u;
          }
          t += " ";
        }
        return t;
      };
      std::set<std::pair<int, int>> cells;
      for (const auto& x : graph)
        for (const auto& y : x.second) cells.insert({x.first, y.first});
      for (const auto& x : full)
        for (const auto& y : x.second) cells.insert({x.first, y.first});
      std::ostringstream line;
      int shown = 0;
      for (const auto& c : cells) {
        const DictEntryList* li = nullptr;
        const DictEntryList* lf = nullptr;
        auto xi = graph.find(c.first);
        if (xi != graph.end()) {
          auto yi = xi->second.find(c.second);
          if (yi != xi->second.end()) li = &yi->second;
        }
        auto xf = full.find(c.first);
        if (xf != full.end()) {
          auto yf = xf->second.find(c.second);
          if (yf != xf->second.end()) lf = &yf->second;
        }
        const bool same = li && lf && li->size() == lf->size() &&
                          std::equal(li->begin(), li->end(), lf->begin(), same_entry);
        if (!same && shown++ < 10) {
          line << " [" << c.first << "," << c.second << "]{"
               << (li ? "reuse" : "new") << "} inc=" << describe(graph, c.first, c.second)
               << " full=" << describe(full, c.first, c.second);
        }
      }
      LOG(ERROR) << "memo cells (" << (reuse ? reuse->length : 0) << "): "
                 << line.str().substr(0, 1400);
      graph = full;
    }
  }
  return graph;
}

void ScriptTranslation::RememberSentenceGraph(const WordGraph& graph,
                                              UserDictionary* user_dict) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  const size_t length = syllable_graph.interpreted_length;
  auto& memos = translator_->sentence_memos_;
  if (memos.empty())
    memos.resize(4);
  // 轮转使用（每帧换一个槽，槽里是最近几帧）。
  size_t slot = translator_->sentence_memo_next_++;
  if (translator_->sentence_memo_next_ >= memos.size())
    translator_->sentence_memo_next_ = 0;
  SentenceMemo next;
  next.input = syllabifier_->input();
  next.start = start_;
  next.length = length;
  next.has_user_dict = !!user_dict;
  next.user_tick = user_dict ? user_dict->tick() : 0;
  collect_edge_marks(syllable_graph, length, next.edges);
  // 只留终点 < length 的词条：终点正好落在输入末尾的边可能是"补全边"，
  // 再往下敲会变。
  for (const auto& x : graph) {
    for (const auto& y : x.second) {
      if (y.first >= 0 && (size_t)y.first < length && !y.second.empty())
        next.graph[x.first][y.first] = y.second;
    }
  }
  next.valid = true;
  memos[slot] = std::move(next);
}

deque<an<Sentence>> ScriptTranslation::MakeSentences(
    Dictionary* dict,
    UserDictionary* user_dict) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  WordGraph graph = PrepareForMakingSentence(dict, user_dict);
  auto sentences =
      poet_->MakeSentences(graph, syllable_graph.interpreted_length,
                           translator_->GetPrecedingText(start_),
                           max_sentences_, sentence_cutoff_threshold_);
  RememberSentenceGraph(graph, user_dict);
  for (auto& sentence : sentences) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
  }
  return sentences;
}

an<Sentence> ScriptTranslation::MakeSentence(Dictionary* dict,
                                             UserDictionary* user_dict) {
  const auto& syllable_graph = syllabifier_->syllable_graph();
  WordGraph graph = PrepareForMakingSentence(dict, user_dict);
  auto sentence =
      poet_->MakeSentence(graph, syllable_graph.interpreted_length,
                          translator_->GetPrecedingText(start_));
  RememberSentenceGraph(graph, user_dict);
  if (sentence) {
    sentence->Offset(start_);
    sentence->set_syllabifier(syllabifier_);
    return sentence;
  }
  return nullptr;
}

}  // namespace rime
