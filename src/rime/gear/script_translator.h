//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-08-07 GONG Chen <chen.sst@gmail.com>
//
#ifndef RIME_SCRIPT_TRANSLATOR_H_
#define RIME_SCRIPT_TRANSLATOR_H_

#include <rime/common.h>
#include <rime/translation.h>
#include <rime/translator.h>
#include <rime/algo/algebra.h>
#include <rime/gear/memory.h>
#include <rime/gear/translator_commons.h>

namespace rime {

class Code;
class Corrector;
struct DictEntry;
class Dictionary;
class Poet;
class ScriptSyllabifier;
class UserDictionary;
struct SyllableGraph;

class ScriptTranslator : public Translator,
                         public Memory,
                         public TranslatorOptions {
 public:
  ScriptTranslator(const Ticket& ticket);

  virtual an<Translation> Query(const string& input,
                                const Segment& segment) override;
  virtual bool Memorize(const CommitEntry& commit_entry) override;
  virtual bool ProcessSegmentOnCommit(CommitEntry& commit_entry,
                                      const Segment& seg) override;

  string FormatPreedit(const string& preedit);
  string Spell(const Code& code);
  string GetPrecedingText(size_t start) const;
  bool UpdateElements(const CommitEntry& commit_entry);
  // 前缀惯性：组句前按本帧输入定出"参照的显示文字"交给 Poet（见 poet.h）。
  void ApplyStablePrefix(ScriptSyllabifier& syllabifier, size_t start);
  // 组句后记下本帧首位候选及每个字已连续显示的帧数，供下一整音节帧参照。
  void RememberStableFrame(const an<Candidate>& top);

  bool ConcatenatePhrases(CommitEntry& commit_entry,
                          const vector<an<Phrase>>& phrases);
  bool SaveCommitEntry(CommitEntry& commit_entry);

  // 组句词图的跨帧记忆（见 script_translator.cc 同名注释）。连续往下敲时，
  // 每隔一两帧音节图的旧部分与之前某一帧逐条相同，那帧算好的词条可以直接
  // 拿来用，不必每个键把所有 (起点, 终点) 重查一遍。留最近几帧轮流用。
  struct SentenceGraphMemo {
    struct EdgeMark {
      size_t from;
      size_t to;
      int32_t syllable;
      int type;
      bool is_correction;
      double credibility;
      bool operator==(const EdgeMark& o) const {
        return from == o.from && to == o.to && syllable == o.syllable &&
               type == o.type && is_correction == o.is_correction &&
               credibility == o.credibility;
      }
    };
    string input;                // 建立时的段内输入
    size_t start = 0;            // 段起点
    size_t length = 0;           // 建立时的 interpreted_length
    uint64_t user_tick = 0;      // 建立时的用户词典 tick（词条权重含时间衰减）
    bool has_user_dict = false;  // 建立时是否挂了用户词典
    bool valid = false;
    std::vector<EdgeMark> edges;  // 起点 < length 的全部边（indices 原序）
    std::map<int, std::map<int, DictEntryList>> graph;  // 只含终点 < length
  };
  std::vector<SentenceGraphMemo> sentence_memos_;
  size_t sentence_memo_next_ = 0;

  // options
  int max_homophones() const { return max_homophones_; }
  int spelling_hints() const { return spelling_hints_; }
  bool always_show_comments() const { return always_show_comments_; }
  // 简拼/混合输入时，即使存在整段精确匹配词也构建组句候选
  // （translator/abbrev_sentences，需 grammar 支持，默认关）。
  bool abbrev_sentences() const { return abbrev_sentences_; }
  // 混合输入下句子候选的质量加成（translator/sentence_quality_boost，默认 0）。
  // 句子候选此前从未设置 quality（默认 0），跨翻译器合并时系统性吃亏
  // （如 英文词 der 压过 的人）。仅在 abbrev_sentences 门控触发时应用，
  // 不影响全拼组句的既有平衡。
  double sentence_quality_boost() const { return sentence_quality_boost_; }
  bool enable_word_completion() const { return enable_word_completion_; }
  // 换位容错（translator/enable_transpose，默认 false）：音节图加相邻字符
  // 互换的纠错边（credibility 惩罚），使 diam/diama 类换位错字仍可达原词。
  bool enable_transpose() const { return enable_transpose_; }
  // 纠错边扫描窗口（translator/correction_scan_window，默认 2）：
  // 四类纠错边（换位/多打/错键/漏打）在每个音节边界顶点探测"剩余输入"
  // 的前 N 个字母位置。2=只罩下一音节声母区（历史行为，韵母区盲区，
  // bug#26）；4/5 可覆盖韵母起始区。候选边数随窗口线性增长，改默认
  // 前必须过守卫门（d1/d3/d5 零回归）。
  int correction_scan_window() const { return correction_scan_window_; }
  // 词首多打删除（translator/enable_word_initial_deletion，默认 false）：
  // 首遍放行"仅输入首字母位置的删除边"——hshangxian（shang 前多打 h）
  // 类错字在二遍修不到（二遍只出词不出句、-8 罚分难进前 9）。限定词首
  // 单边：每查询仅 1 条边，不复发 10-29 全位置删除的垃圾边泛滥（+89%）。
  bool enable_word_initial_deletion() const {
    return enable_word_initial_deletion_;
  }
  // 换位纠错边的 credibility 惩罚（translator/transpose_credibility，
  // 默认 log(0.01)≈-4.6；更负 = 换位候选更难胜过正常解析，用于守卫调参）。
  double transpose_credibility() const { return transpose_credibility_; }
  // 漏字容错（translator/enable_deletion + deletion_credibility，默认关）。
  bool enable_deletion() const { return enable_deletion_; }
  double deletion_credibility() const { return deletion_credibility_; }
  // 邻键替换容错（translator/enable_substitution + substitution_credibility，
  // 默认关）：d7 打错键场景，QWERTY 物理邻键替换的纠错边。
  bool enable_substitution() const { return enable_substitution_; }
  double substitution_credibility() const { return substitution_credibility_; }
  // 漏打容错（translator/enable_insertion + insertion_credibility，默认关）：
  // d7 少打字母场景，虚拟插入一个字母的纠错边。
  bool enable_insertion() const { return enable_insertion_; }
  double insertion_credibility() const { return insertion_credibility_; }
  // 二遍拼接（translator/typo_second_pass，默认 false）：首遍不带 del/sub/ins
  // 边（主列表零污染），触发时二遍带边重查，结果插在首遍候选之后不竞争。
  bool typo_second_pass() const { return typo_second_pass_; }
  // 二遍触发短输入阈值（translator/typo_second_pass_max_input_length，
  // 默认 12）：输入长度 <= 该值常开二遍；超过则需首遍发现退化顶点。
  int typo_second_pass_max_input_length() const {
    return typo_second_pass_max_input_length_;
  }
  // 二遍纠错候选的插入位（translator/typo_second_pass_insert_after，
  // 默认 5）：首遍前 N 个候选之后插入二遍结果；0 = 纯追加到末尾。
  int typo_second_pass_insert_after() const {
    return typo_second_pass_insert_after_;
  }
  // 质量门（translator/typo_second_pass_skip_normal_prefix，默认 true）：
  // 输入能被全拼解释掉时不触发二遍（用户还在正常打字/补全中）。
  bool typo_second_pass_skip_normal_prefix() const {
    return typo_second_pass_skip_normal_prefix_;
  }
  // 竞争晋升（translator/typo_second_pass_compete_floor，默认 -1 = 关）：
  // 二遍最优纠错候选晋升到候选列表首位，其余二遍候选仍走交错拼接。
  // 语义实测修正（62 §二十二）：脚本翻译器的候选 quality 在 Peek 时机
  // 尚未赋值（首遍头部恒 0），"赢过首遍第一名裕度"的比较退化为本旋钮
  // 对纠错候选自身 quality 的绝对下限——分布 1.2~2.2，floor=2 即只放行
  // 顶层质量档的纠错词。全量同池归并（compete v1）不可行：Candidate::
  // compare 跨度/长度优先于 quality，重切分纠错候选无视罚分压页首。
  // 正常输入二遍不触发（skip 门），晋升零扰动——守卫 d1/d4/d5 逐位
  // 复现实证；错字维度 top1 大涨、d3 主线 −0.4（取舍见 62 §二十二）。
  double typo_second_pass_compete_floor() const {
    return typo_second_pass_compete_floor_;
  }
  double exact_match_bias() const { return exact_match_bias_; }
  int max_word_length() const { return max_word_length_; }
  int core_word_length() const;
  Projection* canonicalizer() const { return canonicalizer_.get(); }

 protected:
  bool abbrev_sentences_ = false;
  double sentence_quality_boost_ = 0.;
  bool enable_transpose_ = false;
  int correction_scan_window_ = 2;
  bool enable_word_initial_deletion_ = false;
  double transpose_credibility_ = -4.605170185988091;
  bool enable_deletion_ = false;
  double deletion_credibility_ = -4.605170185988091;
  bool enable_substitution_ = false;
  double substitution_credibility_ = -4.605170185988091;
  bool enable_insertion_ = false;
  double insertion_credibility_ = -4.605170185988091;
  bool typo_second_pass_ = false;
  int typo_second_pass_max_input_length_ = 12;
  int typo_second_pass_insert_after_ = 5;
  bool typo_second_pass_skip_normal_prefix_ = true;
  double typo_second_pass_compete_floor_ = -1;
  int max_homophones_ = 1;
  int spelling_hints_ = 0;
  // 精确读音加成（translator/exact_match_bias，对数权重，默认 ln 15，0 = 关）：
  // 输入每个音节都打完时，读音与输入完全一致的整词在词候选里按
  // weight+bias 排序，读音更长的补全候选不加。补全候选原本靠词频就能
  // 压过精确词（ganji：干净/赶紧 压 感激/赶集），bias 把精确词提上来；
  // 词频差超过 e^bias 时补全词仍然在前（gengxi：更新 不输 更细）。
  // 只作用于系统词典候选，不写入词条 weight：组句、quality、纠错二遍竞争不变。
  double exact_match_bias_ = 2.708050201102210;
  int max_word_length_ = 0;
  int core_word_length_ = 0;
  bool always_show_comments_ = false;
  bool enable_correction_ = false;
  bool enable_word_completion_ = false;
  the<Projection> canonicalizer_;
  the<Corrector> corrector_;
  the<Poet> poet_;
  vector<an<Phrase>> queue_;
  // 前缀惯性状态。只记整音节帧（音节没打完的帧不参照、不记账）：
  //   stable_prefix_bias_  translator/stable_prefix_bias：第 n 项 = 已显示
  //                        n 帧的字的惯性分（超出表尾取末项，空表 = 关）
  //   stable_input_        最近一帧的段起点与输入
  //   stable_display_      那一帧组句时参照的显示文字及其每字帧数
  //   stable_top_          最近一个整音节帧算出的首位候选及其每字已显示帧数
  //   stable_frame_        本帧是整音节帧，组句后要记入 stable_top_
  vector<double> stable_prefix_bias_;
  size_t stable_start_ = 0;
  string stable_input_;
  string stable_display_;
  vector<size_t> stable_display_ages_;
  string stable_top_;
  vector<size_t> stable_ages_;
  bool stable_frame_ = false;
};

}  // namespace rime

#endif  // RIME_SCRIPT_TRANSLATOR_H_
