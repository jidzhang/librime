//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2026-11-30 Moqi: lead with English words while the user spells them
// (full-pinyin schema only), plus auto-space for raw Enter commits.
//
#include <rime/gear/en_keep_filter.h>

#include <algorithm>
#include <cctype>
#include <unordered_set>
#include <vector>

#include <rime/candidate.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/schema.h>
#include <rime/segmentation.h>
#include <rime/processor.h>
#include <rime/key_event.h>
#include <rime/key_table.h>
#include <rime/commit_history.h>

namespace rime {

namespace {

// Pinyin syllable inventory. Generated from the product's PinyinSyllables.inc
// (eval-workspace/gen_en_keep_filter.py) so both sides share one source.
const char* kSyllables[] = {
    "a", "ai", "an", "ang", "ao", "e", "ei", "en", "eng", "er",
    "o", "ou", "ba", "bai", "ban", "bang", "bao", "bei", "ben", "beng",
    "bi", "bian", "biao", "bie", "bin", "bing", "bo", "bu", "ca", "cai",
    "can", "cang", "cao", "ce", "cen", "ceng", "cha", "chai", "chan", "chang",
    "chao", "che", "chen", "cheng", "chi", "chong", "chou", "chu", "chua", "chuai",
    "chuan", "chuang", "chui", "chun", "chuo", "ci", "cong", "cou", "cu", "cuan",
    "cui", "cun", "cuo", "da", "dai", "dan", "dang", "dao", "de", "dei",
    "den", "deng", "di", "dia", "dian", "diao", "die", "ding", "diu", "dong",
    "dou", "du", "duan", "dui", "dun", "duo", "fa", "fan", "fang", "fei",
    "fen", "feng", "fo", "fou", "fu", "ga", "gai", "gan", "gang", "gao",
    "ge", "gei", "gen", "geng", "gong", "gou", "gu", "gua", "guai", "guan",
    "guang", "gui", "gun", "guo", "ha", "hai", "han", "hang", "hao", "he",
    "hei", "hen", "heng", "hong", "hou", "hu", "hua", "huai", "huan", "huang",
    "hui", "hun", "huo", "ji", "jia", "jian", "jiang", "jiao", "jie", "jin",
    "jing", "jiong", "jiu", "ju", "juan", "jue", "jun", "ka", "kai", "kan",
    "kang", "kao", "ke", "kei", "ken", "keng", "kong", "kou", "ku", "kua",
    "kuai", "kuan", "kuang", "kui", "kun", "kuo", "la", "lai", "lan", "lang",
    "lao", "le", "lei", "leng", "li", "lia", "lian", "liang", "liao", "lie",
    "lin", "ling", "liu", "lo", "long", "lou", "lu", "luan", "lun", "luo",
    "lv", "lve", "ma", "mai", "man", "mang", "mao", "me", "mei", "men",
    "meng", "mi", "mian", "miao", "mie", "min", "ming", "miu", "mo", "mou",
    "mu", "na", "nai", "nanang", "nao", "ne", "nei", "nen", "neng", "ni",
    "nian", "niang", "niao", "nie", "nin", "ning", "niu", "nong", "nou", "nu",
    "nuan", "nuo", "nv", "nve", "pa", "pai", "pan", "pang", "pao", "pei",
    "pen", "peng", "pi", "pian", "piao", "pie", "pin", "ping", "po", "pou",
    "pu", "qi", "qian", "qiang", "qiao", "qie", "qin", "qing", "qiong", "qiu",
    "qu", "quan", "que", "qun", "ran", "rang", "rao", "re", "ren", "reng",
    "ri", "rong", "rou", "ru", "rua", "ruan", "rui", "run", "ruo", "sa",
    "sai", "san", "sang", "sao", "se", "sen", "seng", "sha", "shai", "shan",
    "shang", "shao", "she", "shei", "shen", "sheng", "shi", "shou", "shu", "shua",
    "shuai", "shuan", "shuang", "shui", "shun", "shuo", "si", "song", "sou", "su",
    "suan", "sui", "sun", "suo", "ta", "tai", "tan", "tang", "tao", "te",
    "teng", "ti", "tian", "tiao", "tie", "ting", "tong", "tou", "tu", "tuan",
    "tui", "tun", "tuo", "wa", "wai", "wan", "wang", "wei", "wen", "weng",
    "wo", "wu", "xi", "xia", "xian", "xiang", "xiao", "xie", "xin", "xing",
    "xiong", "xiu", "xu", "xuan", "xue", "xun", "ya", "yan", "yang", "yao",
    "ye", "yi", "yin", "ying", "yo", "yong", "you", "yu", "yuan", "yue",
    "yun", "za", "zai", "zan", "zang", "zao", "ze", "zei", "zen", "zeng",
    "zha", "zhai", "zhan", "zhang", "zhao", "zhe", "zhen", "zheng", "zhi", "zhong",
    "zhou", "zhu", "zhua", "zhuai", "zhuan", "zhuang", "zhui", "zhun", "zhuo", "zi",
    "zong", "zou", "zu", "zuan", "zui", "zun", "zuo",
};

const std::unordered_set<string>& SyllableSet() {
  static const std::unordered_set<string> set(
      std::begin(kSyllables), std::end(kSyllables));
  return set;
}

// Every proper prefix of a syllable ("con" of "cong", "sh" of "shi"). An input
// ending in one of these is a syllable the user has not finished typing yet.
const std::unordered_set<string>& SyllablePrefixSet() {
  static const std::unordered_set<string> set = [] {
    std::unordered_set<string> s;
    for (const char* syllable : kSyllables) {
      const string syll(syllable);
      for (size_t n = 1; n < syll.size(); ++n) {
        s.insert(syll.substr(0, n));
      }
    }
    return s;
  }();
  return set;
}

// How deep to look for an English match. Measured on the product: typing
// "comfo" puts "comfort" at index 55 and "website" lands at 87 of the merged
// stream, so a shallow scan misses them. 120 covers both with margin.
constexpr size_t kScanCap = 120;
constexpr size_t kMinInputLen = 2;
// Half-syllable rule applies from this length on (two letters stay English:
// to / so / no lead by agreement).
constexpr size_t kMinPrefixLen = 3;

// Only the full-pinyin schema gets English-first candidates. The double-pinyin
// schemas share the melt_eng translator, and their two-key codes collide with
// English words (2026-12-01 measured on flypy: "go" = 国, "so" = 所, "if" = 陈,
// "dome" = 多么), so hoisting English there steals the top Chinese candidate.
// Wubi and the xingyin schema carry no English translator at all. The prebuild
// hooks this filter into rime_frost only; this guard is the second lock.
constexpr char kFullPinyinSchema[] = "rime_frost";

bool FullPinyinEngine(Engine* engine) {
  return engine && engine->schema() &&
         engine->schema()->schema_id() == kFullPinyinSchema;
}

string LowerAscii(const string& s) {
  string out(s);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

bool IsAsciiLetters(const string& s) {
  if (s.empty()) return false;
  for (char c : s) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return false;
  }
  return true;
}

bool HasUpper(const string& s) {
  for (char c : s) {
    if (c >= 'A' && c <= 'Z') return true;
  }
  return false;
}

// A committed English word, optionally carrying the space en_spacer prepends.
bool IsEnglishWordCommit(const string& s) {
  size_t b = s.find_first_not_of(" \t");
  if (b == string::npos) return false;
  size_t e = s.find_last_not_of(" \t");
  if (e - b + 1 < 1) return false;
  for (size_t i = b; i <= e; ++i) {
    const char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\'')) {
      return false;
    }
  }
  return true;
}

// Candidate text with surrounding blanks and any trailing comment mark removed.
// en_spacer may prepend a space to English words; that must not hide the match.
string BareText(const string& text) {
  const size_t b = text.find_first_not_of(" \t");
  if (b == string::npos) return string();
  const size_t e = text.find_last_not_of(" \t");
  string s = text.substr(b, e - b + 1);
  const size_t sp = s.find(' ');
  if (sp != string::npos) s = s.substr(0, sp);
  return s;
}

bool MatchesInputPrefix(const string& text, const string& lower_input) {
  const string bare = BareText(text);
  if (bare.size() < lower_input.size() || !IsAsciiLetters(bare)) return false;
  return LowerAscii(bare.substr(0, lower_input.size())) == lower_input;
}

// dp[j] == s[0..j) splits into complete syllables.
std::vector<bool> SegmentationDp(const string& s) {
  const size_t n = s.size();
  std::vector<bool> dp(n + 1, false);
  dp[0] = true;
  const auto& syl = SyllableSet();
  for (size_t j = 1; j <= n; ++j) {
    const size_t lo = j > 6 ? j - 6 : 0;
    for (size_t i = j; i-- > lo;) {
      if (dp[i] && syl.count(s.substr(i, j - i)) != 0) {
        dp[j] = true;
        break;
      }
    }
  }
  return dp;
}

// True when s is a run of complete syllables followed by the beginning of one
// more ("con" -> cong, "changsh" -> chang + sh): the user is mid-syllable.
bool IsSyllablePrefix(const string& s) {
  const std::vector<bool> dp = SegmentationDp(s);
  const auto& prefixes = SyllablePrefixSet();
  for (size_t i = 0; i < s.size(); ++i) {
    if (dp[i] && prefixes.count(s.substr(i)) != 0) return true;
  }
  return false;
}

// Language context: the most recent word-like commit decides. Commits with
// neither an ASCII letter nor a CJK ideograph are neutral and skipped --
// that covers half-width punctuation and digits as well as full-width
// punctuation ("hello。" must not turn the context back to Chinese).
bool HasCjkLetter(const string& text) {
  for (size_t i = 0; i + 2 < text.size(); ++i) {
    const unsigned char b0 = text[i];
    if ((b0 & 0xF0) != 0xE0) continue;
    const unsigned cp = ((b0 & 0x0F) << 12) |
                        ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                        (static_cast<unsigned char>(text[i + 2]) & 0x3F);
    // CJK Ext-A + URO + compatibility ideographs
    if ((cp >= 0x3400 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF)) {
      return true;
    }
  }
  return false;
}

bool InEnglishContext(Context* ctx) {
  if (!ctx) return false;
  const auto& history = ctx->commit_history();
  size_t seen = 0;
  for (auto it = history.rbegin(); it != history.rend() && seen < 8; ++it, ++seen) {
    const string& text = it->text;
    bool letter = false;
    for (unsigned char c : text) {
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) letter = true;
    }
    const bool cjk = HasCjkLetter(text);
    if (!letter && !cjk) continue;
    return !cjk && IsEnglishWordCommit(text);
  }
  return false;
}

}  // namespace

EnKeepTranslation::EnKeepTranslation(an<Translation> translation,
                                     CandidateList&& head)
    : translation_(translation), head_(std::move(head)) {
  set_exhausted(head_.empty() && (!translation_ || translation_->exhausted()));
}

bool EnKeepTranslation::Next() {
  if (exhausted()) return false;
  if (cursor_ < head_.size()) {
    ++cursor_;
  } else if (translation_ && !translation_->exhausted()) {
    translation_->Next();
  }
  set_exhausted(cursor_ >= head_.size() &&
                (!translation_ || translation_->exhausted()));
  return !exhausted();
}

an<Candidate> EnKeepTranslation::Peek() {
  if (exhausted()) return nullptr;
  if (cursor_ < head_.size()) return head_[cursor_];
  return translation_ ? translation_->Peek() : nullptr;
}

bool EnKeepFilter::PinyinSegmentable(const string& s) {
  if (s.empty()) return false;
  return SegmentationDp(s).back();
}

bool IsConsonantLetter(char c) {
  return c != 'a' && c != 'e' && c != 'i' && c != 'o' && c != 'u';
}

// Chinese-intent test. A Chinese sentence typed one key at a time spends most
// of its time mid-syllable ("changsh"), and mixed abbreviations end in a run of
// initials ("zaiwokl"). Requiring a full syllable split rejected both and sent
// 41% of Chinese keystrokes into the 120-deep scan (~1.4ms each, 2026-12-01
// measured). So: strip the trailing consonant run (initials, partial zh/ch/sh),
// then the rest must be a complete syllable sequence. A pure-initial string
// ("zh", "kl") counts as Chinese too.
bool LooksLikePinyin(const string& s) {
  // Whole string first: syllables ending in a consonant cluster (rang, song,
  // dong, ben...) must never be stripped before being tested, or the coda
  // reads as a trailing-initial run and the syllable is misclassified. This
  // cost 22 common syllables (2026-12-01: "song" committed the English word
  // under English-first; latent and harmless under the top-5 policy).
  if (EnKeepFilter::PinyinSegmentable(s)) return true;
  size_t end = s.size();
  while (end > 0 && IsConsonantLetter(s[end - 1])) --end;
  if (end == 0) return true;
  return EnKeepFilter::PinyinSegmentable(s.substr(0, end));
}

EnKeepFilter::EnKeepFilter(const Ticket& ticket) : Filter(ticket) {}

size_t EnKeepFilter::PageSize() const {
  if (engine_ && engine_->schema()) {
    const int ps = engine_->schema()->page_size();
    if (ps >= 3 && ps <= 9) return static_cast<size_t>(ps);
  }
  return 5;
}

bool EnKeepFilter::AppliesToSegment(Segment* segment) {
  if (!segment || !engine_ || !engine_->context()) return false;
  return segment->start == 0 && segment->end == engine_->context()->input().size();
}

bool EnKeepFilter::GateBlocks(const string& raw) {
  // The context is part of the memo key: it only changes on commit, and a
  // commit always starts the next composition from a shorter input, but
  // keying it explicitly costs nothing and cannot go stale.
  const bool english_ctx = InEnglishContext(engine_->context());
  const string key = (english_ctx ? "E " : "C ") + raw;
  if (key == memo_input_) return memo_blocked_;
  const string input = LowerAscii(raw);
  // Capital letters mean English intent: pinyin is typed lowercase, and trade
  // acronyms (MOQ / SKU / OEM) are otherwise indistinguishable from syllable
  // strings. With an uppercase letter present the pinyin test is skipped and a
  // lower bound applies; lowercase input keeps the pinyin gate.
  const bool cased = HasUpper(raw);
  // Chinese context, 3+ letters: a half-typed syllable is Chinese too ("con"
  // of cong, "son" of song). 2026-12-04 user report: typing cong filled the
  // whole page with English (con / congress / consider...). Two letters are
  // exempt so to / so / no keep leading as agreed.
  const bool half_syllable =
      !english_ctx && !cased && input.size() >= kMinPrefixLen &&
      IsSyllablePrefix(input);
  memo_blocked_ = input.size() < kMinInputLen ||
                  !IsAsciiLetters(input) ||
                  (!cased && LooksLikePinyin(input)) || half_syllable;
  memo_input_ = key;
  memo_no_match_ = false;
  return memo_blocked_;
}

an<Translation> EnKeepFilter::Apply(an<Translation> translation,
                                    CandidateList* candidates) {
  if (!translation || !engine_ || !engine_->context()) return translation;
  if (!FullPinyinEngine(engine_)) return translation;
  const string raw = engine_->context()->input();
  if (GateBlocks(raw)) {
    last_input_.clear();
    last_leading_en_.clear();
    return translation;
  }
  const string input = LowerAscii(raw);
  // Already searched this exact input to the bottom without finding an
  // English word: the stream is the same on every segmentation pass, so do
  // not pay for the deep scan again.
  if (memo_no_match_) {
    last_input_ = input;
    return translation;
  }

  const size_t page = PageSize();
  // How many English candidates may lead. English context: the whole page.
  // Chinese context: leave at least two Chinese candidates on the page, so a
  // clearly English word (com / command) still leads but never fills the page.
  const size_t limit =
      InEnglishContext(engine_->context()) ? page : (page > 3 ? page - 2 : 1);
  // Stable partition during the scan: English prefix matches go to the en
  // group, everything else to rest. 2026-12-01 trial: surfacing only the
  // first match left the rest of the completion family invisible (typing
  // "propos" showed "propose" alone; "proposal" sat at index 8 on page 2).
  // The whole family now leads, bounded by `limit`.
  CandidateList en, rest;
  while (!translation->exhausted() && en.size() < limit &&
         en.size() + rest.size() < kScanCap) {
    an<Candidate> cand = translation->Peek();
    if (!cand) break;
    // Two-letter input carries too little signal for completion: "je" is not
    // an English word, yet under English-first its completion "jet" pushed
    // the Chinese abbreviation 饥饿(je) off page 1 (jp2 -1, 2026-12-01). For
    // two letters only an exact dictionary word may lead (to/so/do/go/no/be/
    // we/hi); longer inputs keep completion (comf -> comfort).
    const bool ok = MatchesInputPrefix(cand->text(), input) &&
                    (input.size() > 2 ||
                     LowerAscii(BareText(cand->text())) == input);
    if (ok) {
      en.push_back(cand);
    } else {
      rest.push_back(cand);
    }
    translation->Next();
  }

  CandidateList head;
  if (!en.empty()) {
    // Leadership continuity: keep the word that led the previous frame in
    // front while it still matches, so the #1 does not bounce as the user
    // extends the input.
    if (!last_leading_en_.empty()) {
      const string leader = LowerAscii(last_leading_en_);
      for (size_t i = 1; i < en.size(); ++i) {
        if (LowerAscii(BareText(en[i]->text())) == leader) {
          an<Candidate> keep = en[i];
          en.erase(en.begin() + static_cast<long>(i));
          en.insert(en.begin(), keep);
          break;
        }
      }
    }
    head.reserve(en.size() + rest.size());
    head.insert(head.end(), en.begin(), en.end());
    head.insert(head.end(), rest.begin(), rest.end());
    last_leading_en_ = BareText(head[0]->text());
  } else {
    memo_no_match_ = true;
    head.swap(rest);
    // A pass with no hit leaves last_leading_en_ alone: with a multi-segment
    // composition this filter runs once per segment, and a segment holding no
    // English word must not wipe the state set by the segment that does.
    // The state is reset by the gate above as soon as the input stops looking
    // like an English word.
  }
  last_input_ = input;

  return New<EnKeepTranslation>(translation, std::move(head));
}

// ---- en_raw_spacer: auto-space for raw (Enter) commits ----------------------
//
// en_spacer (a candidate filter) only reaches words that are picked from the
// candidate list. A word missing from the English dictionary is committed raw
// with Enter and never passes a filter, so "hello" + "proforma"<Enter> produced
// "helloproforma". This processor gives the raw path the same treatment under
// the same switch: plain Return on a pure-letter composition, right after an
// English word was committed, commits " <input>" instead of "<input>".
// It goes through Context::Commit() so commit_history records the word and
// the following candidate keeps getting its space.
EnRawSpacerProcessor::EnRawSpacerProcessor(const Ticket& ticket)
    : Processor(ticket) {}

ProcessResult EnRawSpacerProcessor::ProcessKeyEvent(const KeyEvent& key_event) {
  if (key_event.modifier() != 0 || key_event.keycode() != XK_Return) {
    return kNoop;
  }
  Context* ctx = engine_->context();
  if (!ctx || !ctx->IsComposing()) return kNoop;
  const string input = ctx->input();
  if (!IsAsciiLetters(input)) return kNoop;
  if (!ctx->get_option("en_spacer")) return kNoop;
  if (!IsEnglishWordCommit(ctx->commit_history().latest_text())) return kNoop;
  // Order matters: set_input rebuilds the composition (with candidates), so
  // the non-confirmed segments must be cleared AFTER it -- otherwise Commit()
  // would emit the top Chinese candidate instead of the raw input.
  ctx->set_input(" " + input);
  ctx->ClearNonConfirmedComposition();
  ctx->Commit();
  return kAccepted;
}

}  // namespace rime
